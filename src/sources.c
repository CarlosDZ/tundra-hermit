#include <dirent.h>
#include <fcntl.h>
#include <limits.h>
#include <pwd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "arena.h"
#include "builtins.h"
#include "exec.h"
#include "sources.h"
#include "trust.h"

#define SPEC_MAX (256 << 10)
#define RUN_TIMEOUT_MS 2000
#define DIR_MAX 5000
#define NAMES_MAX 2048
#define SYS_COMPLETE "/usr/share/tundra/hermit/complete"
#define SYS_TOMES "/usr/share/tundra/tome"
#define USER_TOMES "/.local/share/tundra/tome"

void sources_init(struct sources *src, struct shell *s) {
	memset(src, 0, sizeof *src);
	src->shell = s;
}

void sources_free(struct sources *src) {
	sl_free(&src->path_cmds);
	free(src->path_key);
	for (int i = 0; i < TOME_CACHE; i++) {
		free(src->tomes[i].name);
		free(src->tomes[i].path);
		ttome_free(src->tomes[i].t);
	}
	memset(src, 0, sizeof *src);
}

static const char *shell_var(struct shell *s, const char *name) {
	struct var *x = var_find(&s->vars, name);
	return x && x->val.n ? x->val.v[0] : NULL;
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
	for (struct abbr *a = s->abbrs; a; a = a->next)
		if (!strncmp(a->name, prefix, pl))
			cands_add(out, a->name, strlen(a->name), a->value, 0);
	struct obuf dir = {0};
	if (shell_fn_file(s, "", &dir) == 0) {
		DIR *d = opendir(dir.s);
		struct dirent *de;
		while (d && (de = readdir(d)))
			if (de->d_name[0] != '.' && !strncmp(de->d_name, prefix, pl))
				cands_add(out, de->d_name, strlen(de->d_name), "function", 0);
		if (d)
			closedir(d);
	}
	ob_free(&dir);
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
	struct obuf b = {0};
	int rc = trusted_read(path, SPEC_MAX, &b);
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

static int tome_dir(struct sources *src, int user, struct obuf *dir) {
	dir->n = 0;
	if (!user) {
		ob_adds(dir, SYS_TOMES);
		return 0;
	}
	const char *home = shell_var(src->shell, "HOME");
	if (!home || !*home)
		return -1;
	ob_adds(dir, home);
	ob_adds(dir, USER_TOMES);
	return 0;
}

static struct ttome *tome_read(const char *path, struct timespec *mtime) {
	struct stat st;
	struct obuf b = {0};
	struct ttome *t = NULL;
	if (trusted_file(path, &st) &&
	    trusted_read(path, TTOME_SIZE_MAX, &b) == 0) {
		struct ttome_error err;
		t = ttome_parse(b.s ? b.s : "", b.n, &err);
		*mtime = st.st_mtim;
	}
	ob_free(&b);
	return t;
}

static struct ttome *tome_find(struct sources *src, const char *name,
                               char **path, struct timespec *mtime) {
	struct obuf p = {0};
	for (int user = 1; user >= 0; user--) {
		if (tome_dir(src, user, &p) < 0)
			continue;
		ob_add(&p, '/');
		for (const char *c = name; *c; c++)
			ob_add(&p, *c == ' ' ? '-' : *c);
		ob_adds(&p, ".tome");
		struct ttome *t = tome_read(p.s, mtime);
		if (t && !strcmp(t->name, name)) {
			*path = xstrdup(p.s);
			ob_free(&p);
			return t;
		}
		ttome_free(t);
	}
	ob_free(&p);
	return NULL;
}

static struct ttome *troff_find(struct sources *src, const char *name) {
	char page[256], path[4096];
	int n = snprintf(page, sizeof page, "%s", name);
	if (n < 0 || (size_t)n >= sizeof page)
		return NULL;
	for (char *c = page; *c; c++)
		if (*c == ' ')
			*c = '-';
	const char *mp = shell_var(src->shell, "MANPATH");
	static const char *const secs[] = {"1", "8"};
	for (int k = 0; k < 2; k++) {
		if (ttome_man_find(mp, secs[k], page, path, sizeof path) < 0)
			continue;
		struct ttome_error err;
		size_t len;
		char *text = ttome_man_read(path, &len, &err);
		if (!text)
			continue;
		struct ttome *t = ttome_troff(text, len, &err);
		free(text);
		if (t)
			return t;
	}
	return NULL;
}

static int same_time(struct timespec a, struct timespec b) {
	return a.tv_sec == b.tv_sec && a.tv_nsec == b.tv_nsec;
}

static void tome_dirs(struct sources *src, struct timespec *t) {
	struct obuf d = {0};
	for (int user = 0; user < 2; user++) {
		struct stat st;
		t[user] = (struct timespec){0, 0};
		if (tome_dir(src, user, &d) == 0 && stat(d.s, &st) == 0)
			t[user] = st.st_mtim;
	}
	ob_free(&d);
}

static int tome_fresh(struct sources *src, const struct tome_slot *sl) {
	struct stat st;
	if (sl->man)
		return 1;
	if (sl->path)
		return stat(sl->path, &st) == 0 && same_time(st.st_mtim, sl->mtime);
	struct timespec now[2];
	tome_dirs(src, now);
	return same_time(now[0], sl->dirs[0]) && same_time(now[1], sl->dirs[1]);
}

static const struct ttome *tome_slot(struct sources *src, const char *name,
                                     int man) {
	if (!*name || name[0] == '.' || name[0] == ' ' || strchr(name, '/'))
		return NULL;
	for (int i = 0; i < TOME_CACHE; i++) {
		struct tome_slot *sl = &src->tomes[i];
		if (sl->name && sl->man == man && !strcmp(sl->name, name)) {
			if (tome_fresh(src, sl))
				return sl->t;
			free(sl->name);
			sl->name = NULL;
		}
	}
	struct tome_slot *sl = &src->tomes[src->tome_next];
	src->tome_next = (src->tome_next + 1) % TOME_CACHE;
	free(sl->name);
	free(sl->path);
	ttome_free(sl->t);
	memset(sl, 0, sizeof *sl);
	sl->man = man;
	if (man) {
		sl->t = troff_find(src, name);
	} else {
		tome_dirs(src, sl->dirs);
		sl->t = tome_find(src, name, &sl->path, &sl->mtime);
	}
	sl->name = xstrdup(name);
	return sl->t;
}

static const struct ttome *tome_page(void *ctx, const char *name) {
	return tome_slot(ctx, name, 0);
}

static const struct ttome *man_page(void *ctx, const char *name) {
	return tome_slot(ctx, name, 1);
}

static int tome_entry(const struct dirent *d) {
	size_t n = strlen(d->d_name);
	return d->d_name[0] != '.' && n > 5 && !strcmp(d->d_name + n - 5, ".tome");
}

static void tome_subs(void *ctx, const char *cmd, const char *prefix,
                      struct cands *out) {
	struct sources *src = ctx;
	if (!*cmd || cmd[0] == '.' || strchr(cmd, '/') || strchr(cmd, ' '))
		return;
	size_t cl = strlen(cmd), pl = strlen(prefix);
	struct obuf dir = {0}, p = {0};
	for (int user = 1; user >= 0; user--) {
		if (tome_dir(src, user, &dir) < 0)
			continue;
		struct dirent **list;
		int n = scandir(dir.s, &list, tome_entry, alphasort);
		for (int i = 0; i < n; i++) {
			const char *f = list[i]->d_name;
			if (!strncmp(f, cmd, cl) && f[cl] == '-' &&
			    !strncmp(f + cl + 1, prefix, pl)) {
				p.n = 0;
				ob_adds(&p, dir.s);
				ob_add(&p, '/');
				ob_adds(&p, f);
				struct timespec mt;
				struct ttome *t = tome_read(p.s, &mt);
				const char *nm = t ? t->name : "";
				if (!strncmp(nm, cmd, cl) && nm[cl] == ' ' &&
				    !strchr(nm + cl + 1, ' ') &&
				    !strncmp(nm + cl + 1, prefix, pl))
					cands_add(out, nm + cl + 1, strlen(nm + cl + 1), t->brief,
					          0);
				ttome_free(t);
			}
			free(list[i]);
		}
		if (n >= 0)
			free(list);
	}
	ob_free(&dir);
	ob_free(&p);
}

static void words_of(const char *path, const char *key, const char *prefix,
                     struct cands *out) {
	FILE *f = fopen(path, "re");
	if (!f)
		return;
	char line[1024];
	size_t pl = strlen(prefix);
	while (fgets(line, sizeof line, f) && out->n < NAMES_MAX) {
		char *hash = strchr(line, '#');
		if (hash)
			*hash = '\0';
		char *save = NULL;
		char *w = strtok_r(line, " \t\r\n", &save);
		if (!w || (key && strcasecmp(w, key) != 0))
			continue;
		for (w = strtok_r(NULL, " \t\r\n", &save); w;
		     w = strtok_r(NULL, " \t\r\n", &save))
			if (!strpbrk(w, "*?!") && !strncmp(w, prefix, pl))
				cands_add(out, w, strlen(w), NULL, 0);
	}
	fclose(f);
}

static void names_of(void *ctx, const char *type, const char *prefix,
                     struct cands *out) {
	struct sources *src = ctx;
	if (!strcmp(type, "user")) {
		size_t pl = strlen(prefix);
		setpwent();
		struct passwd *pw;
		while ((pw = getpwent()) && out->n < NAMES_MAX)
			if (!strncmp(pw->pw_name, prefix, pl))
				cands_add(out, pw->pw_name, strlen(pw->pw_name), NULL, 0);
		endpwent();
		return;
	}
	const char *home = shell_var(src->shell, "HOME");
	if (home && *home) {
		struct obuf p = {0};
		ob_adds(&p, home);
		ob_adds(&p, "/.ssh/config");
		words_of(p.s, "Host", prefix, out);
		ob_free(&p);
	}
	words_of("/etc/hosts", NULL, prefix, out);
}

void sources_env(struct sources *src, struct comp_env *env) {
	env->ctx = src;
	env->commands = add_commands;
	env->variables = add_variables;
	env->files = add_files;
	env->spec = load_spec;
	env->run = run_cmd;
	env->tome = tome_page;
	env->man = man_page;
	env->subs = tome_subs;
	env->names = names_of;
}
