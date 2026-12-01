#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "arena.h"
#include "builtins.h"
#include "exec.h"
#include "sources.h"

#define SPEC_MAX (256 << 10)
#define MAN_IN_MAX (1 << 20)
#define MAN_OUT_MAX (4 << 20)
#define RUN_TIMEOUT_MS 2000
#define MAN_TIMEOUT_MS 2000
#define DIR_MAX 5000
#define SYS_COMPLETE "/usr/share/tundra/hermit/complete"
#define DEFAULT_MANPATH "/usr/local/share/man:/usr/share/man"

void sources_init(struct sources *src, struct shell *s) {
	memset(src, 0, sizeof *src);
	src->shell = s;
}

void sources_free(struct sources *src) {
	sl_free(&src->path_cmds);
	free(src->path_key);
	for (int i = 0; i < MAN_CACHE; i++) {
		free(src->man_name[i]);
		ob_free(&src->man_text[i]);
	}
	memset(src, 0, sizeof *src);
}

static int trusted_stat(const struct stat *st) {
	return (st->st_uid == 0 || st->st_uid == getuid()) &&
	       !(st->st_mode & (S_IWGRP | S_IWOTH));
}

int trusted_file(const char *path, struct stat *st) {
	if (stat(path, st) < 0 || !S_ISREG(st->st_mode) || !trusted_stat(st))
		return 0;
	char *dir = xstrdup(path);
	char *slash = strrchr(dir, '/');
	struct stat ds;
	int ok = 1;
	if (slash) {
		*slash = '\0';
		ok = stat(*dir ? dir : "/", &ds) == 0 && trusted_stat(&ds);
	}
	free(dir);
	return ok;
}

static const char *shell_var(struct shell *s, const char *name) {
	struct var *x = var_find(&s->vars, name);
	return x && x->val.n ? x->val.v[0] : NULL;
}

static int read_all(int fd, size_t max, struct obuf *out) {
	char buf[8192];
	for (;;) {
		ssize_t r = read(fd, buf, sizeof buf);
		if (r < 0 && errno == EINTR)
			continue;
		if (r < 0)
			return -1;
		if (r == 0)
			return 0;
		if (out->n + (size_t)r > max)
			return -1;
		ob_addn(out, buf, (size_t)r);
	}
}

static void path_join(struct obuf *b, struct shell *s) {
	struct var *x = var_find(&s->vars, "PATH");
	b->n = 0;
	for (size_t i = 0; x && i < x->val.n; i++) {
		if (i)
			ob_add(b, ':');
		ob_adds(b, x->val.v[i]);
	}
	ob_add(b, '\0');
}

static void refresh_path(struct sources *src) {
	struct obuf key = {0};
	path_join(&key, src->shell);
	struct timespec sum = {0, 0};
	for (char *p = key.s; *p;) {
		size_t n = strcspn(p, ":");
		char save = p[n];
		p[n] = '\0';
		struct stat st;
		if (stat(*p ? p : ".", &st) == 0) {
			sum.tv_sec += st.st_mtim.tv_sec;
			sum.tv_nsec += st.st_mtim.tv_nsec;
		}
		p[n] = save;
		p += n + (save ? 1 : 0);
	}
	if (src->path_key && strcmp(src->path_key, key.s) == 0 &&
	    sum.tv_sec == src->path_mtime_sum.tv_sec &&
	    sum.tv_nsec == src->path_mtime_sum.tv_nsec) {
		ob_free(&key);
		return;
	}
	sl_clear(&src->path_cmds);
	free(src->path_key);
	src->path_key = xstrdup(key.s);
	src->path_mtime_sum = sum;
	for (char *p = key.s; *p;) {
		size_t n = strcspn(p, ":");
		char save = p[n];
		p[n] = '\0';
		DIR *d = opendir(*p ? p : ".");
		if (d) {
			struct dirent *de;
			while ((de = readdir(d))) {
				if (de->d_name[0] == '.')
					continue;
				struct stat st;
				if (fstatat(dirfd(d), de->d_name, &st, 0) == 0 &&
				    S_ISREG(st.st_mode) && (st.st_mode & 0111))
					sl_pushs(&src->path_cmds, de->d_name);
			}
			closedir(d);
		}
		p[n] = save;
		p += n + (save ? 1 : 0);
	}
	ob_free(&key);
}

static void add_commands(void *ctx, const char *prefix, struct cands *out) {
	struct sources *src = ctx;
	struct shell *s = src->shell;
	size_t pl = strlen(prefix);
	static const char *const kws[] = {"if", "for", "while",  "switch",
	                                  "fn", "let", "export", "else"};
	for (size_t i = 0; i < sizeof kws / sizeof kws[0]; i++)
		if (!strncmp(kws[i], prefix, pl))
			cands_add(out, kws[i], strlen(kws[i]), "keyword", 0);
	const char *b;
	for (size_t i = 0; (b = builtin_name(i)); i++)
		if (!strncmp(b, prefix, pl))
			cands_add(out, b, strlen(b), "builtin", 0);
	for (struct func *f = s->funcs; f; f = f->next)
		if (!strncmp(f->name, prefix, pl))
			cands_add(out, f->name, strlen(f->name), "function", 0);
	refresh_path(src);
	for (size_t i = 0; i < src->path_cmds.n; i++)
		if (!strncmp(src->path_cmds.v[i], prefix, pl))
			cands_add(out, src->path_cmds.v[i], strlen(src->path_cmds.v[i]),
			          NULL, 0);
}

static void add_variables(void *ctx, const char *prefix, struct cands *out) {
	struct sources *src = ctx;
	size_t pl = strlen(prefix);
	for (struct scope *sc = src->shell->vars.cur; sc; sc = sc->parent)
		for (struct var *x = sc->vars; x; x = x->next)
			if (!strncmp(x->name, prefix, pl))
				cands_add(out, x->name, strlen(x->name), NULL, 0);
	static const char *const special[] = {"status", "argv"};
	for (size_t i = 0; i < 2; i++)
		if (!strncmp(special[i], prefix, pl))
			cands_add(out, special[i], strlen(special[i]), NULL, 0);
}

static void add_files(void *ctx, const char *dir, const char *prefix, int which,
                      struct cands *out) {
	struct sources *src = ctx;
	struct obuf path = {0};
	if (dir[0] == '~' && (dir[1] == '/' || !dir[1])) {
		const char *home = shell_var(src->shell, "HOME");
		ob_adds(&path, home ? home : "");
		ob_adds(&path, dir + 1);
	} else {
		ob_adds(&path, *dir ? dir : ".");
	}
	DIR *d = opendir(path.s);
	ob_free(&path);
	if (!d)
		return;
	size_t pl = strlen(prefix), seen = 0;
	struct dirent *de;
	while ((de = readdir(d)) && seen < DIR_MAX) {
		const char *nm = de->d_name;
		if (!strcmp(nm, ".") || !strcmp(nm, ".."))
			continue;
		if (nm[0] == '.' && prefix[0] != '.')
			continue;
		if (strncmp(nm, prefix, pl) != 0)
			continue;
		seen++;
		struct stat st;
		int is_dir = de->d_type == DT_DIR, exec = 0;
		if (de->d_type == DT_LNK || de->d_type == DT_UNKNOWN ||
		    which == FILES_EXEC) {
			if (fstatat(dirfd(d), nm, &st, 0) == 0) {
				is_dir = S_ISDIR(st.st_mode);
				exec = S_ISREG(st.st_mode) && (st.st_mode & 0111);
			}
		}
		if (which == FILES_DIRS && !is_dir)
			continue;
		if (which == FILES_EXEC && !is_dir && !exec)
			continue;
		cands_add(out, nm, strlen(nm), NULL, is_dir);
	}
	closedir(d);
}

static int read_spec(const char *path, struct tconf *g) {
	struct stat st;
	if (!trusted_file(path, &st) || st.st_size > SPEC_MAX)
		return -1;
	int fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return -1;
	struct obuf b = {0};
	int rc = read_all(fd, SPEC_MAX, &b);
	close(fd);
	if (rc == 0)
		rc = tconf_parse(b.s ? b.s : "", b.n, g);
	ob_free(&b);
	return rc;
}

static int load_spec(void *ctx, const char *cmd, struct tconf *g) {
	struct sources *src = ctx;
	if (!*cmd || cmd[0] == '.' || strchr(cmd, '/'))
		return -1;
	const char *home = shell_var(src->shell, "HOME");
	struct obuf p = {0};
	int rc = -1;
	if (home && *home) {
		ob_adds(&p, home);
		ob_adds(&p, "/.config/tundra/hermit-complete/");
		ob_adds(&p, cmd);
		rc = read_spec(p.s, g);
	}
	if (rc < 0) {
		p.n = 0;
		ob_adds(&p, SYS_COMPLETE "/");
		ob_adds(&p, cmd);
		rc = read_spec(p.s, g);
	}
	ob_free(&p);
	return rc;
}

static int run_cmd(void *ctx, const char *cmd, struct obuf *out) {
	struct sources *src = ctx;
	return shell_capture(src->shell, cmd, out, RUN_TIMEOUT_MS) < 0 ? -1 : 0;
}

static int gunzip(int fd, struct obuf *out) {
	int p[2];
	if (pipe2(p, O_CLOEXEC) < 0)
		return -1;
	fflush(NULL);
	pid_t pid = fork();
	if (pid < 0) {
		close(p[0]);
		close(p[1]);
		return -1;
	}
	if (pid == 0) {
		int null = open("/dev/null", O_WRONLY);
		dup2(fd, STDIN_FILENO);
		dup2(p[1], STDOUT_FILENO);
		if (null >= 0)
			dup2(null, STDERR_FILENO);
		execlp("gzip", "gzip", "-dc", (char *)NULL);
		_exit(127);
	}
	close(p[1]);
	struct timespec t0;
	clock_gettime(CLOCK_MONOTONIC, &t0);
	int bad = 0;
	for (;;) {
		struct timespec t1;
		clock_gettime(CLOCK_MONOTONIC, &t1);
		long left = MAN_TIMEOUT_MS - ((t1.tv_sec - t0.tv_sec) * 1000 +
		                              (t1.tv_nsec - t0.tv_nsec) / 1000000);
		struct pollfd pf = {p[0], POLLIN, 0};
		int r = left > 0 ? poll(&pf, 1, (int)left) : 0;
		if (r < 0 && errno == EINTR)
			continue;
		if (r <= 0) {
			bad = 1;
			break;
		}
		char buf[8192];
		ssize_t n = read(p[0], buf, sizeof buf);
		if (n < 0 && errno == EINTR)
			continue;
		if (n <= 0)
			break;
		if (out->n + (size_t)n > MAN_OUT_MAX) {
			bad = 1;
			break;
		}
		ob_addn(out, buf, (size_t)n);
	}
	close(p[0]);
	if (bad)
		kill(pid, SIGKILL);
	int ws;
	while (waitpid(pid, &ws, 0) < 0 && errno == EINTR)
		;
	return bad || !WIFEXITED(ws) || WEXITSTATUS(ws) ? -1 : 0;
}

static int read_page(const char *path, struct obuf *out) {
	int fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return -1;
	struct stat st;
	int rc = -1;
	if (fstat(fd, &st) == 0 && S_ISREG(st.st_mode) &&
	    st.st_size <= MAN_IN_MAX) {
		size_t n = strlen(path);
		rc = n > 3 && !strcmp(path + n - 3, ".gz")
		         ? gunzip(fd, out)
		         : read_all(fd, MAN_OUT_MAX, out);
	}
	close(fd);
	return rc;
}

static int find_page(const char *root, const char *rel, struct obuf *out) {
	static const char *const ext[] = {".gz", ""};
	for (int k = 0; k < 2; k++) {
		struct obuf p = {0};
		ob_adds(&p, root);
		ob_add(&p, '/');
		ob_adds(&p, rel);
		ob_adds(&p, ext[k]);
		out->n = 0;
		int rc = read_page(p.s, out);
		ob_free(&p);
		if (rc == 0)
			return 0;
	}
	return -1;
}

static int man_lookup(struct sources *src, const char *name, struct obuf *out) {
	const char *mp = shell_var(src->shell, "MANPATH");
	char *paths = xstrdup(mp && *mp ? mp : DEFAULT_MANPATH);
	static const char *const secs[] = {"1", "8"};
	int rc = -1;
	for (char *p = paths; *p && rc < 0;) {
		size_t n = strcspn(p, ":");
		char save = p[n];
		p[n] = '\0';
		for (int k = 0; k < 2 && rc < 0 && *p; k++) {
			struct obuf rel = {0};
			ob_adds(&rel, "man");
			ob_adds(&rel, secs[k]);
			ob_add(&rel, '/');
			ob_adds(&rel, name);
			ob_add(&rel, '.');
			ob_adds(&rel, secs[k]);
			if (find_page(p, rel.s, out) == 0) {
				rc = 0;
				if (out->n > 4 && !strncmp(out->s, ".so ", 4)) {
					size_t e = strcspn(out->s + 4, "\n \t");
					char *to = xmalloc(e + 1);
					memcpy(to, out->s + 4, e);
					to[e] = '\0';
					size_t tl = strlen(to);
					if (tl > 3 && !strcmp(to + tl - 3, ".gz"))
						to[tl - 3] = '\0';
					if (!strstr(to, "..") && find_page(p, to, out) < 0)
						rc = -1;
					free(to);
				}
			}
			ob_free(&rel);
		}
		p[n] = save;
		p += n + (save ? 1 : 0);
	}
	free(paths);
	return rc;
}

static int man_page(void *ctx, const char *name, struct obuf *out) {
	struct sources *src = ctx;
	if (!*name || strchr(name, '/'))
		return -1;
	for (int i = 0; i < MAN_CACHE; i++) {
		if (src->man_name[i] && !strcmp(src->man_name[i], name)) {
			if (!src->man_text[i].n)
				return -1;
			ob_addn(out, src->man_text[i].s, src->man_text[i].n);
			return 0;
		}
	}
	int slot = src->man_next;
	src->man_next = (src->man_next + 1) % MAN_CACHE;
	free(src->man_name[slot]);
	src->man_name[slot] = xstrdup(name);
	src->man_text[slot].n = 0;
	struct obuf text = {0};
	if (man_lookup(src, name, &text) == 0 && text.n)
		ob_addn(&src->man_text[slot], text.s, text.n);
	ob_free(&text);
	if (!src->man_text[slot].n)
		return -1;
	ob_addn(out, src->man_text[slot].s, src->man_text[slot].n);
	return 0;
}

void sources_env(struct sources *src, struct comp_env *env) {
	env->ctx = src;
	env->commands = add_commands;
	env->variables = add_variables;
	env->files = add_files;
	env->spec = load_spec;
	env->run = run_cmd;
	env->man = man_page;
}
