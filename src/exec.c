#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <pwd.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "builtins.h"
#include "exec.h"
#include "jobs.h"
#include "parse.h"
#include "strops.h"
#include "trust.h"

#define NESTING_MAX 1000
#define CAPTURE_MAX (1 << 20)
#define FN_FILE_MAX (256 << 10)
#define DEFAULT_PATH "/usr/local/bin:/usr/bin:/bin"

volatile sig_atomic_t shell_interrupted;

static int ex_run(struct shell *s, struct node *n);
static void ex_null_fds(int all);

void shell_error(struct shell *s, const char *fmt, ...) {
	char msg[1024];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(msg, sizeof msg, fmt, ap);
	va_end(ap);
	if (s->interactive || s->line <= 0)
		fprintf(stderr, "hermit: %s\n", msg);
	else if (s->script)
		fprintf(stderr, "hermit: %s:%d:%d: %s\n", s->script, s->line, s->col,
		        msg);
	else
		fprintf(stderr, "hermit: %d:%d: %s\n", s->line, s->col, msg);
}

int shell_out(const char *buf, size_t n) {
	while (n > 0) {
		ssize_t w = write(STDOUT_FILENO, buf, n);
		if (w < 0) {
			if (errno == EINTR)
				continue;
			return -1;
		}
		buf += w;
		n -= (size_t)w;
	}
	return 0;
}

static void on_interrupt(int sig) {
	(void)sig;
	shell_interrupted = 1;
}

static struct shell *hup_shell;

static void on_hangup(int sig) {
	if (hup_shell && hup_shell->jobctl)
		jobs_hangup(hup_shell);
	struct sigaction sa;
	memset(&sa, 0, sizeof sa);
	sigemptyset(&sa.sa_mask);
	sa.sa_handler = SIG_DFL;
	sigaction(sig, &sa, NULL);
	raise(sig);
}

static const int shell_sigs[] = {SIGINT,  SIGQUIT, SIGTERM, SIGHUP,
                                 SIGTSTP, SIGTTIN, SIGTTOU};

void shell_signals(struct shell *s) {
	struct sigaction sa;
	memset(&sa, 0, sizeof sa);
	sigemptyset(&sa.sa_mask);
	for (size_t i = 0; i < sizeof shell_sigs / sizeof shell_sigs[0]; i++) {
		int sig = shell_sigs[i];
		sa.sa_handler = sig == SIGINT   ? on_interrupt
		                : sig == SIGHUP ? on_hangup
		                                : SIG_IGN;
		sigaction(sig, &sa, NULL);
	}
	hup_shell = s;
	s->interactive = 1;
}

static void ex_default_signals(struct shell *s, int full) {
	if (!s->interactive)
		return;
	struct sigaction sa;
	memset(&sa, 0, sizeof sa);
	sigemptyset(&sa.sa_mask);
	sa.sa_handler = SIG_DFL;
	for (size_t i = 0; i < sizeof shell_sigs / sizeof shell_sigs[0]; i++) {
		int sig = shell_sigs[i];
		if (!full && (sig == SIGTSTP || sig == SIGTTIN || sig == SIGTTOU))
			continue;
		sigaction(sig, &sa, NULL);
	}
}

enum { FORK_PLAIN, FORK_JOB, FORK_DETACH };

static pid_t ex_fork(struct shell *s, struct job *j, int how) {
	fflush(NULL);
	int jc = s->jobctl && j;
	pid_t pid = fork();
	if (pid < 0) {
		shell_error(s, "cannot fork: %s", strerror(errno));
		return -1;
	}
	if (pid == 0) {
		if (jc) {
			pid_t pg = j->pgid ? j->pgid : getpid();
			setpgid(0, pg);
			if (j->fg)
				tcsetpgrp(s->tty, pg);
		}
		ex_default_signals(s, how != FORK_PLAIN || !s->jobctl);
		s->interactive = 0;
		s->jobctl = 0;
		s->jobs = NULL;
		s->subshell = 1;
		s->nbg = 0;
		return 0;
	}
	if (j) {
		if (jc)
			setpgid(pid, j->pgid ? j->pgid : pid);
		if (!j->pgid)
			j->pgid = pid;
		job_add_pid(j, pid);
		if (jc && j->fg)
			tcsetpgrp(s->tty, j->pgid);
	}
	return pid;
}

static struct job *ex_job(struct node *n, char **argv, int fg) {
	if (n && n->text)
		return job_new(n->text, fg);
	struct obuf b = {0};
	for (size_t i = 0; argv && argv[i]; i++) {
		if (i)
			ob_add(&b, ' ');
		ob_adds(&b, argv[i]);
	}
	struct job *j = job_new(b.s ? b.s : "", fg);
	ob_free(&b);
	return j;
}

static _Noreturn void ex_child_exit(struct shell *s, int st) {
	if (s->ctl == CTL_EXIT || s->ctl == CTL_RETURN)
		st = s->ctl_n;
	_exit(st & 255);
}

static int ex_wait(struct shell *s, pid_t pid) {
	int ws;
	while (waitpid(pid, &ws, 0) < 0)
		if (errno != EINTR)
			return 127;
	if (WIFSIGNALED(ws)) {
		if (WTERMSIG(ws) == SIGINT && shell_interrupted && s->ctl == CTL_NONE) {
			s->ctl = CTL_INTR;
			s->ctl_n = 130;
		}
		return 128 + WTERMSIG(ws);
	}
	shell_interrupted = 0;
	return WIFEXITED(ws) ? WEXITSTATUS(ws) : 1;
}

int shell_wait(struct shell *s, pid_t pid) { return ex_wait(s, pid); }

static int ex_leaf(struct shell *s, struct node *n, int st) {
	if (st != 0 && s->strict && s->ctl == CTL_NONE) {
		s->ctl = CTL_ABORT;
		s->fail_line = n ? n->line : s->line;
		s->fail_col = n ? n->col : s->col;
	}
	return st;
}

static int ex_caught(struct shell *s, struct node *n) {
	int st = ex_run(s, n);
	if (s->ctl == CTL_ABORT)
		s->ctl = CTL_NONE;
	return st;
}

static int ex_sub(void *ctx, struct node *n, char **out, size_t *len);

static int ex_list_dir(void *ctx, const char *dir, dir_entry_fn each,
                       void *arg) {
	(void)ctx;
	DIR *d = opendir(dir);
	if (!d)
		return -1;
	struct dirent *de;
	size_t dl = strlen(dir);
	while ((de = readdir(d))) {
		const char *nm = de->d_name;
		if (nm[0] == '.' && (!nm[1] || (nm[1] == '.' && !nm[2])))
			continue;
		int is_dir = de->d_type == DT_DIR, is_link = de->d_type == DT_LNK;
		if (de->d_type == DT_LNK || de->d_type == DT_UNKNOWN) {
			char *p = xmalloc(dl + strlen(nm) + 2);
			sprintf(p, "%s/%s", dir, nm);
			struct stat st;
			if (de->d_type == DT_UNKNOWN && lstat(p, &st) == 0)
				is_link = S_ISLNK(st.st_mode);
			if (stat(p, &st) == 0)
				is_dir = S_ISDIR(st.st_mode);
			free(p);
		}
		each(arg, nm, is_dir, is_link);
	}
	closedir(d);
	return 0;
}

static int ex_stat_path(void *ctx, const char *path, int *is_dir) {
	(void)ctx;
	struct stat st;
	if (stat(path, &st) < 0 && lstat(path, &st) < 0)
		return -1;
	*is_dir = S_ISDIR(st.st_mode);
	return 0;
}

static const char *ex_home(void *ctx, const char *user) {
	(void)ctx;
	struct passwd *pw = user ? getpwnam(user) : getpwuid(getuid());
	return pw ? pw->pw_dir : NULL;
}

static const struct expand_ops ex_ops = {ex_sub, ex_list_dir, ex_stat_path,
                                         ex_home};

static const struct expand_ops ex_glob_ops = {NULL, ex_list_dir, ex_stat_path,
                                              ex_home};

static void ex_expand_setup(struct shell *s, struct expand *e,
                            struct arena *a) {
	memset(e, 0, sizeof *e);
	e->vars = &s->vars;
	e->frame = s->frame;
	e->status = s->status;
	e->sub_status = -1;
	e->pid = s->pid;
	e->last_bg = s->last_bg;
	e->strict = s->strict;
	e->arena = a;
	e->ops = &ex_ops;
	e->ctx = s;
}

static void ex_expand_error(struct shell *s, struct expand *e) {
	if (e->line > 0) {
		s->line = e->line;
		s->col = e->col;
	}
	shell_error(s, "%s", e->err[0] ? e->err : "expansion failed");
}

static int ex_sub(void *ctx, struct node *n, char **out, size_t *len) {
	struct shell *s = ctx;
	int p[2];
	if (pipe2(p, O_CLOEXEC) < 0) {
		shell_error(s, "cannot make a pipe: %s", strerror(errno));
		return -1;
	}
	pid_t pid = ex_fork(s, NULL, FORK_PLAIN);
	if (pid < 0) {
		close(p[0]);
		close(p[1]);
		return -1;
	}
	if (pid == 0) {
		close(p[0]);
		if (p[1] != STDOUT_FILENO) {
			dup2(p[1], STDOUT_FILENO);
			close(p[1]);
		}
		if (n && n->kind == NODE_CMD)
			s->tail = n;
		int st = ex_run(s, n);
		ex_child_exit(s, st);
	}
	close(p[1]);
	struct obuf b = {0};
	char buf[4096];
	for (;;) {
		ssize_t r = read(p[0], buf, sizeof buf);
		if (r < 0 && errno == EINTR)
			continue;
		if (r <= 0)
			break;
		ob_addn(&b, buf, (size_t)r);
	}
	close(p[0]);
	*out = b.s;
	*len = b.n;
	return ex_wait(s, pid);
}

struct saved {
	struct {
		int fd, copy;
	} *v;
	size_t n, cap;
};

static int ex_save(struct saved *sv, int fd) {
	if (!sv)
		return 0;
	for (size_t i = 0; i < sv->n; i++)
		if (sv->v[i].fd == fd)
			return 0;
	int c = fcntl(fd, F_DUPFD_CLOEXEC, 10);
	if (c < 0 && errno != EBADF)
		return -1;
	if (sv->n == sv->cap) {
		sv->cap = sv->cap ? sv->cap * 2 : 4;
		sv->v = xrealloc(sv->v, sv->cap * sizeof *sv->v);
	}
	sv->v[sv->n].fd = fd;
	sv->v[sv->n].copy = c;
	sv->n++;
	return 0;
}

static void ex_restore(struct saved *sv) {
	for (size_t i = sv->n; i-- > 0;) {
		if (sv->v[i].copy >= 0) {
			dup2(sv->v[i].copy, sv->v[i].fd);
			close(sv->v[i].copy);
		} else {
			close(sv->v[i].fd);
		}
	}
	free(sv->v);
	memset(sv, 0, sizeof *sv);
}

static void ex_drop(struct saved *sv) {
	for (size_t i = 0; i < sv->n; i++)
		if (sv->v[i].copy >= 0)
			close(sv->v[i].copy);
	free(sv->v);
	memset(sv, 0, sizeof *sv);
}

static int ex_text_fd(const char *s, size_t n) {
	int fd = memfd_create("hermit-text", MFD_CLOEXEC);
	if (fd < 0)
		return -1;
	while (n > 0) {
		ssize_t w = write(fd, s, n);
		if (w < 0) {
			if (errno == EINTR)
				continue;
			close(fd);
			return -1;
		}
		s += w;
		n -= (size_t)w;
	}
	if (lseek(fd, 0, SEEK_SET) < 0) {
		close(fd);
		return -1;
	}
	return fd;
}

static char *ex_target(struct shell *s, struct expand *e, struct word *w) {
	struct strlist l = {0};
	if (expand_word(e, w, 1, &l) < 0) {
		ex_expand_error(s, e);
		sl_free(&l);
		return NULL;
	}
	if (l.n != 1) {
		shell_error(s, "a redirection needs one file, not %zu", l.n);
		sl_free(&l);
		return NULL;
	}
	char *p = arena_strndup(e->arena, l.v[0], strlen(l.v[0]));
	sl_free(&l);
	return p;
}

static int ex_open_redir(struct shell *s, struct redir *r, struct expand *e) {
	if (r->kind == REDIR_HEREDOC || r->kind == REDIR_HERESTRING) {
		char *text = "";
		if (r->target && expand_string(e, r->target, &text) < 0) {
			ex_expand_error(s, e);
			return -1;
		}
		struct obuf b = {0};
		ob_adds(&b, text);
		if (r->kind == REDIR_HERESTRING)
			ob_add(&b, '\n');
		int fd = ex_text_fd(b.s ? b.s : "", b.n);
		ob_free(&b);
		if (fd < 0)
			shell_error(s, "cannot hold the text: %s", strerror(errno));
		return fd;
	}
	char *path = ex_target(s, e, r->target);
	if (!path)
		return -1;
	int fl = O_WRONLY | O_CREAT | O_TRUNC;
	if (r->kind == REDIR_IN)
		fl = O_RDONLY;
	else if (r->kind == REDIR_APPEND || r->kind == REDIR_BOTH_APPEND)
		fl = O_WRONLY | O_CREAT | O_APPEND;
	int fd = open(path, fl | O_CLOEXEC, 0666);
	if (fd < 0)
		shell_error(s, "%s: %s", path, strerror(errno));
	return fd;
}

static int ex_redirs(struct shell *s, struct redir *r, struct saved *sv,
                     struct arena *a) {
	struct expand e;
	for (; r; r = r->next) {
		s->line = r->line;
		s->col = r->col;
		if (r->fd > 9 || (r->kind == REDIR_DUP && r->to > 9)) {
			shell_error(s, "only file descriptors 0 to 9 can be redirected");
			return -1;
		}
		if (r->kind == REDIR_DUP) {
			if (fcntl(r->to, F_GETFD) < 0) {
				shell_error(s, "%d: bad file descriptor", r->to);
				return -1;
			}
			if (r->to == r->fd)
				continue;
			if (ex_save(sv, r->fd) < 0 || dup2(r->to, r->fd) < 0) {
				shell_error(s, "%d: %s", r->fd, strerror(errno));
				return -1;
			}
			continue;
		}
		if (r->kind == REDIR_CLOSE) {
			if (ex_save(sv, r->fd) < 0) {
				shell_error(s, "%d: %s", r->fd, strerror(errno));
				return -1;
			}
			close(r->fd);
			continue;
		}
		ex_expand_setup(s, &e, a);
		int fd = ex_open_redir(s, r, &e);
		if (fd < 0)
			return -1;
		if (fd < 10) {
			int hi = fcntl(fd, F_DUPFD_CLOEXEC, 10);
			close(fd);
			if (hi < 0) {
				shell_error(s, "%s", strerror(errno));
				return -1;
			}
			fd = hi;
		}
		int both = r->kind == REDIR_BOTH || r->kind == REDIR_BOTH_APPEND;
		int to[2] = {both ? 1 : r->fd, both ? 2 : -1};
		for (int k = 0; k < 2; k++) {
			if (to[k] < 0)
				continue;
			if (ex_save(sv, to[k]) < 0 || dup2(fd, to[k]) < 0) {
				shell_error(s, "%d: %s", to[k], strerror(errno));
				close(fd);
				return -1;
			}
		}
		close(fd);
	}
	return 0;
}

int shell_glob_matches(struct shell *s, const char *text) {
	struct arena a;
	arena_init(&a);
	struct parse_error pe;
	struct node *n = parse_program(&a, text, strlen(text), &pe);
	int ok = 1;
	if (n && n->kind == NODE_CMD && n->words && !n->words->next && !n->env &&
	    !n->redirs) {
		struct expand e;
		ex_expand_setup(s, &e, &a);
		e.strict = 0;
		e.ops = &ex_glob_ops;
		struct strlist l = {0};
		ok = expand_word(&e, n->words, 1, &l) == 0;
		sl_free(&l);
	}
	arena_free(&a);
	return ok;
}

int shell_capture(struct shell *s, const char *text, struct obuf *out,
                  int timeout_ms) {
	struct arena a;
	arena_init(&a);
	struct parse_error pe;
	struct node *prog = parse_program(&a, text, strlen(text), &pe);
	int p[2];
	if (!prog || pipe2(p, O_CLOEXEC) < 0) {
		arena_free(&a);
		return -1;
	}
	pid_t pid = ex_fork(s, NULL, FORK_PLAIN);
	if (pid < 0) {
		close(p[0]);
		close(p[1]);
		arena_free(&a);
		return -1;
	}
	if (pid == 0) {
		setpgid(0, 0);
		ex_null_fds(1);
		dup2(p[1], STDOUT_FILENO);
		close(p[0]);
		close(p[1]);
		s->strict = 0;
		int st = ex_run(s, prog);
		ex_child_exit(s, st);
	}
	setpgid(pid, pid);
	close(p[1]);
	struct timespec t0;
	clock_gettime(CLOCK_MONOTONIC, &t0);
	int killed = 0;
	for (;;) {
		struct timespec t1;
		clock_gettime(CLOCK_MONOTONIC, &t1);
		long left = timeout_ms - ((t1.tv_sec - t0.tv_sec) * 1000 +
		                          (t1.tv_nsec - t0.tv_nsec) / 1000000);
		struct pollfd pf = {p[0], POLLIN, 0};
		int r = left > 0 ? poll(&pf, 1, (int)left) : 0;
		if (r < 0 && errno == EINTR)
			continue;
		if (r <= 0) {
			killpg(pid, SIGKILL);
			killed = 1;
			break;
		}
		char buf[4096];
		ssize_t n = read(p[0], buf, sizeof buf);
		if (n < 0 && errno == EINTR)
			continue;
		if (n <= 0)
			break;
		if (out->n + (size_t)n > CAPTURE_MAX) {
			killpg(pid, SIGKILL);
			killed = 1;
			break;
		}
		ob_addn(out, buf, (size_t)n);
	}
	close(p[0]);
	int ws;
	while (waitpid(pid, &ws, 0) < 0 && errno == EINTR)
		;
	arena_free(&a);
	if (killed)
		return -1;
	return WIFEXITED(ws) ? WEXITSTATUS(ws) : 128 + WTERMSIG(ws);
}

int shell_find_path(struct shell *s, const char *name, char *buf, size_t n) {
	if (!*name)
		return -1;
	struct var *x = var_find(&s->vars, "PATH");
	struct obuf all = {0};
	if (!x) {
		ob_adds(&all, DEFAULT_PATH);
	} else {
		if (x->val.n == 0) {
			ob_free(&all);
			return -1;
		}
		for (size_t i = 0; i < x->val.n; i++) {
			if (i)
				ob_add(&all, ':');
			ob_adds(&all, x->val.v[i]);
		}
	}
	const char *p = all.s;
	int found = -1;
	for (;;) {
		const char *end = strchr(p, ':');
		size_t dl = end ? (size_t)(end - p) : strlen(p);
		int w = dl ? snprintf(buf, n, "%.*s/%s", (int)dl, p, name)
		           : snprintf(buf, n, "%s", name);
		struct stat st;
		if (w > 0 && (size_t)w < n && stat(buf, &st) == 0 &&
		    S_ISREG(st.st_mode) && access(buf, X_OK) == 0) {
			found = 0;
			break;
		}
		if (!end)
			break;
		p = end + 1;
	}
	ob_free(&all);
	return found;
}

static int ex_resolve(struct shell *s, const char *name, char *path, size_t n) {
	if (strchr(name, '/')) {
		if (strlen(name) >= n) {
			shell_error(s, "%s: path too long", name);
			return 126;
		}
		strcpy(path, name);
		return 0;
	}
	if (shell_find_path(s, name, path, n) < 0) {
		shell_error(s, "%s: command not found", name);
		return 127;
	}
	return 0;
}

static int ex_execve(const char *path, char **argv, char **env) {
	execve(path, argv, env);
	int err = errno;
	if (err == ENOEXEC) {
		size_t n = 0;
		while (argv[n])
			n++;
		char **v = xmalloc((n + 2) * sizeof *v);
		v[0] = "sh";
		v[1] = (char *)path;
		for (size_t i = 1; i <= n; i++)
			v[i + 1] = argv[i];
		execve("/bin/sh", v, env);
		free(v);
	}
	return err;
}

static _Noreturn void ex_exec_child(struct shell *s, const char *path,
                                    char **argv, char **env) {
	int err = ex_execve(path, argv, env);
	shell_error(s, "%s: %s", argv[0], strerror(err));
	_exit(err == ENOENT ? 127 : 126);
}

int shell_exec(struct shell *s, char **argv) {
	char path[PATH_MAX];
	int rc = ex_resolve(s, argv[0], path, sizeof path);
	if (rc)
		return rc;
	char **env = vars_environ(&s->vars);
	int was = s->interactive;
	ex_default_signals(s, 1);
	fflush(NULL);
	int err = ex_execve(path, argv, env);
	if (was)
		shell_signals(s);
	vars_environ_free(env);
	shell_error(s, "%s: %s", argv[0], strerror(err));
	return err == ENOENT ? 127 : 126;
}

struct prefix {
	size_t n;
	char **names;
	struct strlist *vals;
};

static struct scope *ex_push_prefix(struct shell *s, struct prefix *pf,
                                    struct scope *parent) {
	struct scope *prev = scope_push(&s->vars, parent);
	for (size_t i = 0; pf && i < pf->n; i++) {
		if (var_set(&s->vars, pf->names[i], pf->vals[i].v, pf->vals[i].n,
		            SCOPE_LET) == 0)
			var_find(&s->vars, pf->names[i])->exported = 1;
	}
	return prev;
}

int shell_setvar(struct shell *s, const char *name, char *const *vals,
                 size_t n) {
	if (s->prefix_scope && s->prefix_scope == s->vars.cur &&
	    !var_find(&s->vars, name)) {
		struct scope *cur = s->vars.cur;
		s->vars.cur = cur->parent;
		int rc = var_set(&s->vars, name, vals, n, SCOPE_LET);
		s->vars.cur = cur;
		return rc;
	}
	return var_set(&s->vars, name, vals, n, SCOPE_NEAREST);
}

void shell_export(struct shell *s, const char *name, const char *val) {
	struct scope *cur = s->vars.cur;
	if (!var_find(&s->vars, name))
		s->vars.cur = s->vars.global;
	char *v[] = {(char *)val};
	var_set(&s->vars, name, v, 1, SCOPE_EXPORT);
	s->vars.cur = cur;
}

struct func *shell_func(struct shell *s, const char *name) {
	for (struct func *f = s->funcs; f; f = f->next)
		if (strcmp(f->name, name) == 0)
			return f;
	return NULL;
}

static int ex_call_fn(struct shell *s, struct node *def, char **argv,
                      size_t argc, struct prefix *pf, struct redir *redirs,
                      struct arena *a) {
	if (s->nesting >= NESTING_MAX) {
		shell_error(s, "%s: functions nested too deeply", argv[0]);
		return 1;
	}
	struct frame fr = {s->frame ? s->frame->name : "hermit", argv + 1,
	                   argc - 1};
	struct scope *prev = ex_push_prefix(s, pf, s->vars.global);
	size_t k = 1;
	for (struct word *w = def->words; w; w = w->next, k++) {
		const char *name = w->parts ? w->parts->text : "";
		if (var_set(&s->vars, name, argv + (k < argc ? k : argc),
		            k < argc ? 1 : 0, SCOPE_LET) < 0) {
			shell_error(s, "%s: bad parameter name %s", argv[0], name);
			scope_pop(&s->vars, prev);
			return 2;
		}
	}
	struct frame *pframe = s->frame;
	int loops = s->loops;
	struct scope *pfs = s->prefix_scope;
	s->frame = &fr;
	s->loops = 0;
	s->prefix_scope = NULL;
	s->nesting++;
	s->calls++;
	struct saved sv = {0};
	int st;
	if (ex_redirs(s, redirs, &sv, a) < 0 ||
	    ex_redirs(s, def->redirs, &sv, a) < 0) {
		st = 1;
	} else {
		st = ex_run(s, def->a);
		if (s->ctl == CTL_RETURN) {
			st = s->ctl_n;
			s->ctl = CTL_NONE;
		} else if (s->ctl == CTL_ABORT) {
			s->ctl = CTL_NONE;
		}
	}
	ex_restore(&sv);
	s->calls--;
	s->nesting--;
	s->prefix_scope = pfs;
	s->loops = loops;
	s->frame = pframe;
	scope_pop(&s->vars, prev);
	return st;
}

static int ex_builtin(struct shell *s, const struct builtin *b, char **argv,
                      size_t argc, struct prefix *pf, struct redir *redirs,
                      struct arena *a) {
	struct scope *prev = NULL, *pfs = s->prefix_scope;
	int pushed = pf && pf->n;
	if (pushed) {
		prev = ex_push_prefix(s, pf, s->vars.cur);
		s->prefix_scope = s->vars.cur;
	}
	struct saved sv = {0};
	int st;
	s->keep_redirs = 0;
	if (ex_redirs(s, redirs, &sv, a) < 0)
		st = 1;
	else
		st = b->fn(s, (int)argc, argv);
	if (s->keep_redirs)
		ex_drop(&sv);
	else
		ex_restore(&sv);
	s->keep_redirs = 0;
	s->prefix_scope = pfs;
	if (pushed)
		scope_pop(&s->vars, prev);
	return st;
}

static int ex_external(struct shell *s, struct node *n, char **argv,
                       struct prefix *pf, struct redir *redirs,
                       struct arena *a) {
	char path[PATH_MAX];
	int rc = ex_resolve(s, argv[0], path, sizeof path);
	if (rc)
		return rc;
	char **env;
	if (pf && pf->n) {
		struct scope *prev = ex_push_prefix(s, pf, s->vars.cur);
		env = vars_environ(&s->vars);
		scope_pop(&s->vars, prev);
	} else {
		env = vars_environ(&s->vars);
	}
	if (n && s->subshell && s->tail == n) {
		if (ex_redirs(s, redirs, NULL, a) < 0)
			_exit(1);
		ex_exec_child(s, path, argv, env);
	}
	struct job *j = ex_job(n, argv, 1);
	pid_t pid = ex_fork(s, j, FORK_JOB);
	if (pid < 0) {
		job_free(j);
		vars_environ_free(env);
		return 1;
	}
	if (pid == 0) {
		if (ex_redirs(s, redirs, NULL, a) < 0)
			_exit(1);
		ex_exec_child(s, path, argv, env);
	}
	vars_environ_free(env);
	return job_foreground(s, j);
}

void shell_abbr(struct shell *s, const char *name, const char *value) {
	struct abbr *a = s->abbrs;
	while (a && strcmp(a->name, name) != 0)
		a = a->next;
	if (!a) {
		a = xmalloc(sizeof *a);
		a->name = xstrdup(name);
		a->value = NULL;
		a->next = s->abbrs;
		s->abbrs = a;
	}
	free(a->value);
	a->value = xstrdup(value);
}

const char *shell_abbr_find(struct shell *s, const char *name) {
	for (struct abbr *a = s->abbrs; a; a = a->next)
		if (strcmp(a->name, name) == 0)
			return a->value;
	return NULL;
}

int shell_fn_file(struct shell *s, const char *name, struct obuf *path) {
	if (name[0] == '.' || strchr(name, '/'))
		return -1;
	struct var *home = var_find(&s->vars, "HOME");
	if (!home || !home->val.n || !home->val.v[0][0])
		return -1;
	ob_adds(path, home->val.v[0]);
	ob_adds(path, "/.config/tundra/hermit-fn");
	if (*name) {
		ob_add(path, '/');
		ob_adds(path, name);
	}
	struct stat st;
	return stat(path->s, &st) == 0 ? 0 : -1;
}

struct func *shell_autoload(struct shell *s, const char *name) {
	struct obuf path = {0}, text = {0};
	struct func *f = NULL;
	if (!*name || shell_fn_file(s, name, &path) < 0) {
		ob_free(&path);
		return NULL;
	}
	if (trusted_read(path.s, FN_FILE_MAX, &text) < 0) {
		shell_error(s, "%s: ignored, others can write it or it cannot be read",
		            path.s);
	} else {
		struct scope *cur = s->vars.cur;
		struct frame *frame = s->frame;
		const char *script = s->script;
		int line = s->line, col = s->col;
		s->vars.cur = s->vars.global;
		s->frame = &s->top;
		s->script = path.s;
		shell_eval(s, text.s ? text.s : "", text.n, NULL);
		s->script = script;
		s->frame = frame;
		s->vars.cur = cur;
		s->line = line;
		s->col = col;
		f = shell_func(s, name);
		if (!f)
			shell_error(s, "%s: does not define the function %s", path.s, name);
	}
	ob_free(&path);
	ob_free(&text);
	return f;
}

static int ex_dispatch(struct shell *s, struct node *n, char **argv,
                       size_t argc, struct prefix *pf, struct redir *redirs,
                       struct arena *a, int skip_fn) {
	struct func *f = skip_fn ? NULL : shell_func(s, argv[0]);
	if (!f && !skip_fn)
		f = shell_autoload(s, argv[0]);
	if (f)
		return ex_call_fn(s, f->def, argv, argc, pf, redirs, a);
	const struct builtin *b = builtin_find(argv[0]);
	if (b)
		return ex_builtin(s, b, argv, argc, pf, redirs, a);
	return ex_external(s, n, argv, pf, redirs, a);
}

int shell_call(struct shell *s, char **argv, size_t argc, int skip_fn) {
	struct arena a;
	arena_init(&a);
	int st = ex_dispatch(s, NULL, argv, argc, NULL, NULL, &a, skip_fn);
	arena_free(&a);
	return st;
}

static int ex_cmd(struct shell *s, struct node *n) {
	struct arena a;
	arena_init(&a);
	struct expand e;
	ex_expand_setup(s, &e, &a);
	struct strlist argv = {0};
	struct prefix pf = {0};
	int st = 0;
	size_t na = 0;
	for (struct assign *x = n->env; x; x = x->next)
		na++;
	if (na) {
		pf.names = arena_alloc(&a, na * sizeof *pf.names);
		pf.vals = xmalloc(na * sizeof *pf.vals);
		memset(pf.vals, 0, na * sizeof *pf.vals);
	}
	if (expand_words(&e, n->words, 1, &argv) < 0) {
		ex_expand_error(s, &e);
		st = 1;
		goto out;
	}
	for (struct assign *x = n->env; x; x = x->next) {
		pf.names[pf.n] = x->name;
		if (expand_word(&e, x->value, 0, &pf.vals[pf.n++]) < 0) {
			ex_expand_error(s, &e);
			st = 1;
			goto out;
		}
	}
	s->line = n->line;
	s->col = n->col;
	if (argv.n == 0) {
		for (size_t i = 0; i < pf.n && !st; i++) {
			if (var_set(&s->vars, pf.names[i], pf.vals[i].v, pf.vals[i].n,
			            SCOPE_NEAREST) < 0) {
				shell_error(s, "cannot assign to %s", pf.names[i]);
				st = 1;
			}
		}
		struct saved sv = {0};
		if (!st && ex_redirs(s, n->redirs, &sv, &a) < 0)
			st = 1;
		ex_restore(&sv);
		if (!st && e.sub_status >= 0)
			st = e.sub_status;
		goto out;
	}
	st = ex_dispatch(s, n, argv.v, argv.n, &pf, n->redirs, &a, 0);
out:
	for (size_t i = 0; i < pf.n; i++)
		sl_free(&pf.vals[i]);
	free(pf.vals);
	sl_free(&argv);
	arena_free(&a);
	return ex_leaf(s, n, st);
}

static int ex_assign(struct shell *s, struct node *n) {
	struct arena a;
	arena_init(&a);
	struct expand e;
	ex_expand_setup(s, &e, &a);
	struct saved sv = {0};
	int st = 0;
	if (ex_redirs(s, n->redirs, &sv, &a) < 0) {
		st = 1;
		goto out;
	}
	for (struct assign *x = n->env; x && !st; x = x->next) {
		struct strlist vals = {0};
		int rc = x->list ? expand_words(&e, x->value, 1, &vals)
		                 : expand_word(&e, x->value, 0, &vals);
		if (rc < 0) {
			ex_expand_error(s, &e);
			st = 1;
		} else if (var_set(&s->vars, x->name, vals.v, vals.n,
		                   (enum assign_scope)n->flag) < 0) {
			s->line = n->line;
			s->col = n->col;
			shell_error(s, "cannot assign to %s", x->name);
			st = 1;
		}
		sl_free(&vals);
	}
	if (!st && e.sub_status >= 0)
		st = e.sub_status;
out:
	ex_restore(&sv);
	arena_free(&a);
	return ex_leaf(s, n, st);
}

static int ex_pipe(struct shell *s, struct node *n) {
	struct job *j = ex_job(n, NULL, 1);
	int in = -1, failed = 0;
	for (struct node *c = n->a; c; c = c->next) {
		int p[2] = {-1, -1};
		if (c->next && pipe2(p, O_CLOEXEC) < 0) {
			shell_error(s, "cannot make a pipe: %s", strerror(errno));
			failed = 1;
			break;
		}
		pid_t pid = ex_fork(s, j, FORK_JOB);
		if (pid < 0) {
			if (p[0] >= 0) {
				close(p[0]);
				close(p[1]);
			}
			failed = 1;
			break;
		}
		if (pid == 0) {
			if (in >= 0) {
				dup2(in, STDIN_FILENO);
				close(in);
			}
			if (p[1] >= 0) {
				dup2(p[1], STDOUT_FILENO);
				close(p[1]);
				close(p[0]);
			}
			if (c->kind == NODE_CMD)
				s->tail = c;
			int st = ex_run(s, c);
			ex_child_exit(s, st);
		}
		if (in >= 0)
			close(in);
		if (p[1] >= 0)
			close(p[1]);
		in = p[0];
	}
	if (in >= 0)
		close(in);
	if (j->n == 0) {
		job_free(j);
		return 1;
	}
	int st = job_foreground(s, j);
	return failed ? 1 : st;
}

static void ex_add_bg(struct shell *s, pid_t pid) {
	shell_reap(s);
	if (s->nbg == s->capbg) {
		s->capbg = s->capbg ? s->capbg * 2 : 8;
		s->bg = xrealloc(s->bg, s->capbg * sizeof *s->bg);
	}
	s->bg[s->nbg++] = pid;
	s->last_bg = pid;
}

static void ex_null_fds(int all) {
	int fd = open("/dev/null", O_RDWR);
	if (fd < 0)
		return;
	dup2(fd, STDIN_FILENO);
	if (all) {
		dup2(fd, STDOUT_FILENO);
		dup2(fd, STDERR_FILENO);
	}
	if (fd > 2)
		close(fd);
}

static _Noreturn void ex_bg_child(struct shell *s, struct node *n, int detach,
                                  int null_in) {
	if (null_in || detach)
		ex_null_fds(detach);
	if (n->a && n->a->kind == NODE_CMD)
		s->tail = n->a;
	int st = ex_run(s, n->a);
	ex_child_exit(s, st);
}

static int ex_bg(struct shell *s, struct node *n) {
	if (!n->flag && s->jobctl) {
		struct job *j = ex_job(n->a, NULL, 0);
		pid_t pid = ex_fork(s, j, FORK_JOB);
		if (pid < 0) {
			job_free(j);
			return ex_leaf(s, n, 1);
		}
		if (pid == 0)
			ex_bg_child(s, n, 0, 0);
		jobs_add(s, j);
		s->last_bg = pid;
		fprintf(stderr, "[%d] %ld\n", j->id, (long)pid);
		return 0;
	}
	if (!n->flag) {
		pid_t pid = ex_fork(s, NULL, FORK_PLAIN);
		if (pid < 0)
			return ex_leaf(s, n, 1);
		if (pid == 0)
			ex_bg_child(s, n, 0, 1);
		ex_add_bg(s, pid);
		return 0;
	}
	int p[2];
	if (pipe2(p, O_CLOEXEC) < 0) {
		shell_error(s, "cannot make a pipe: %s", strerror(errno));
		return ex_leaf(s, n, 1);
	}
	pid_t mid = ex_fork(s, NULL, FORK_DETACH);
	if (mid < 0) {
		close(p[0]);
		close(p[1]);
		return ex_leaf(s, n, 1);
	}
	if (mid == 0) {
		close(p[0]);
		setsid();
		pid_t g = fork();
		if (g == 0) {
			close(p[1]);
			ex_bg_child(s, n, 1, 1);
		}
		ssize_t w = write(p[1], &g, sizeof g);
		_exit(w == (ssize_t)sizeof g && g > 0 ? 0 : 1);
	}
	close(p[1]);
	pid_t g = -1;
	ssize_t r;
	while ((r = read(p[0], &g, sizeof g)) < 0 && errno == EINTR)
		;
	close(p[0]);
	int st = ex_wait(s, mid);
	if (st || r != (ssize_t)sizeof g) {
		shell_error(s, "cannot detach the command");
		return ex_leaf(s, n, 1);
	}
	s->last_bg = g;
	return 0;
}

static int ex_subshell(struct shell *s, struct node *n) {
	struct job *j = ex_job(n, NULL, 1);
	pid_t pid = ex_fork(s, j, FORK_JOB);
	if (pid < 0) {
		job_free(j);
		return 1;
	}
	if (pid == 0) {
		struct arena a;
		arena_init(&a);
		if (ex_redirs(s, n->redirs, NULL, &a) < 0)
			_exit(1);
		if (n->a && n->a->kind == NODE_CMD)
			s->tail = n->a;
		int st = ex_run(s, n->a);
		ex_child_exit(s, st);
	}
	return job_foreground(s, j);
}

static int ex_loop_ctl(struct shell *s) {
	if (s->ctl == CTL_BREAK) {
		if (--s->ctl_n <= 0)
			s->ctl = CTL_NONE;
		return 1;
	}
	if (s->ctl == CTL_CONTINUE) {
		if (--s->ctl_n <= 0) {
			s->ctl = CTL_NONE;
			return 0;
		}
		return 1;
	}
	return s->ctl != CTL_NONE;
}

static int ex_for(struct shell *s, struct node *n) {
	struct arena a;
	arena_init(&a);
	struct expand e;
	ex_expand_setup(s, &e, &a);
	struct strlist l = {0};
	int rc = expand_words(&e, n->words, 1, &l);
	if (rc < 0)
		ex_expand_error(s, &e);
	arena_free(&a);
	if (rc < 0) {
		sl_free(&l);
		return ex_leaf(s, n, 1);
	}
	struct scope *prev = scope_push(&s->vars, s->vars.cur);
	int st = 0;
	s->loops++;
	for (size_t i = 0; i < l.n; i++) {
		if (var_set(&s->vars, n->name, &l.v[i], 1, SCOPE_LET) < 0) {
			s->line = n->line;
			s->col = n->col;
			shell_error(s, "cannot assign to %s", n->name);
			st = ex_leaf(s, n, 1);
			break;
		}
		st = ex_run(s, n->a);
		if (ex_loop_ctl(s))
			break;
	}
	s->loops--;
	scope_pop(&s->vars, prev);
	sl_free(&l);
	return st;
}

static int ex_arith(struct shell *s, struct node *n, const char *text,
                    long *v) {
	*v = 1;
	if (!text || !*text)
		return 0;
	struct arena a;
	arena_init(&a);
	struct expand e;
	ex_expand_setup(s, &e, &a);
	int rc = arith_text(&e, text, v);
	if (rc < 0) {
		s->line = n->line;
		s->col = n->col;
		shell_error(s, "%s", e.err[0] ? e.err : "bad arithmetic");
	}
	arena_free(&a);
	return rc;
}

static int ex_lead_name(const char *t, char *name, size_t n) {
	while (*t == ' ' || *t == '\t')
		t++;
	size_t k = 0;
	if (!(*t == '_' || (*t >= 'a' && *t <= 'z') || (*t >= 'A' && *t <= 'Z')))
		return 0;
	while (*t == '_' || (*t >= 'a' && *t <= 'z') || (*t >= 'A' && *t <= 'Z') ||
	       (*t >= '0' && *t <= '9')) {
		if (k + 1 >= n)
			return 0;
		name[k++] = *t++;
	}
	name[k] = '\0';
	while (*t == ' ' || *t == '\t')
		t++;
	return t[0] == '=' && t[1] != '=';
}

static int ex_cfor(struct shell *s, struct node *n) {
	struct scope *prev = scope_push(&s->vars, s->vars.cur);
	int st = 0;
	long v;
	char name[128];
	if (ex_lead_name(n->init, name, sizeof name)) {
		char *zero[] = {"0"};
		var_set(&s->vars, name, zero, 1, SCOPE_LET);
	}
	if (ex_arith(s, n, n->init, &v) < 0) {
		st = ex_leaf(s, n, 1);
		goto out;
	}
	s->loops++;
	for (;;) {
		if (ex_arith(s, n, n->cond, &v) < 0) {
			st = ex_leaf(s, n, 1);
			break;
		}
		if (!v)
			break;
		st = ex_run(s, n->a);
		if (ex_loop_ctl(s))
			break;
		if (ex_arith(s, n, n->step, &v) < 0) {
			st = ex_leaf(s, n, 1);
			break;
		}
	}
	s->loops--;
out:
	scope_pop(&s->vars, prev);
	return st;
}

static int ex_while(struct shell *s, struct node *n) {
	int st = 0;
	s->loops++;
	for (;;) {
		int c = ex_caught(s, n->a);
		if (s->ctl != CTL_NONE) {
			if (ex_loop_ctl(s))
				break;
			continue;
		}
		if (c != 0)
			break;
		st = ex_run(s, n->b);
		if (ex_loop_ctl(s))
			break;
	}
	s->loops--;
	return st;
}

static int ex_switch(struct shell *s, struct node *n) {
	struct arena a;
	arena_init(&a);
	struct expand e;
	ex_expand_setup(s, &e, &a);
	struct strlist v = {0}, pats = {0};
	int st = 0;
	if (expand_word(&e, n->words, 0, &v) < 0) {
		ex_expand_error(s, &e);
		st = ex_leaf(s, n, 1);
		goto out;
	}
	if (v.n > 1) {
		shell_error(s, "switch needs one value, not %zu", v.n);
		st = ex_leaf(s, n, 1);
		goto out;
	}
	const char *val = v.n ? v.v[0] : "";
	for (struct node *c = n->a; c; c = c->next) {
		int hit = 0;
		for (struct word *w = c->words; w && !hit; w = w->next) {
			if (expand_patterns(&e, w, &pats) < 0) {
				ex_expand_error(s, &e);
				st = ex_leaf(s, n, 1);
				goto out;
			}
			for (size_t i = 0; i < pats.n && !hit; i++)
				hit = pattern_match(pats.v[i], val);
			sl_clear(&pats);
		}
		if (hit) {
			st = ex_run(s, c->a);
			break;
		}
	}
out:
	sl_free(&pats);
	sl_free(&v);
	arena_free(&a);
	return st;
}

static int ex_block(struct shell *s, struct node *n) {
	struct scope *prev = scope_push(&s->vars, s->vars.cur);
	int st = ex_run(s, n->a);
	scope_pop(&s->vars, prev);
	return st;
}

static int ex_if(struct shell *s, struct node *n) {
	int c = ex_caught(s, n->a);
	if (s->ctl != CTL_NONE)
		return c;
	if (c == 0)
		return ex_run(s, n->b);
	return n->c ? ex_run(s, n->c) : 0;
}

static int ex_compound(struct shell *s, struct node *n) {
	struct saved sv = {0};
	int st = 0;
	if (n->redirs) {
		struct arena a;
		arena_init(&a);
		int rc = ex_redirs(s, n->redirs, &sv, &a);
		arena_free(&a);
		if (rc < 0) {
			ex_restore(&sv);
			return ex_leaf(s, n, 1);
		}
	}
	switch (n->kind) {
	case NODE_BLOCK:
		st = ex_block(s, n);
		break;
	case NODE_IF:
		st = ex_if(s, n);
		break;
	case NODE_FOR:
		st = ex_for(s, n);
		break;
	case NODE_CFOR:
		st = ex_cfor(s, n);
		break;
	case NODE_WHILE:
		st = ex_while(s, n);
		break;
	case NODE_SWITCH:
		st = ex_switch(s, n);
		break;
	default:
		break;
	}
	ex_restore(&sv);
	return st;
}

static void ex_define(struct shell *s, struct node *n) {
	struct func *f = shell_func(s, n->name);
	if (!f) {
		f = xmalloc(sizeof *f);
		f->name = xstrdup(n->name);
		f->next = s->funcs;
		s->funcs = f;
	}
	f->def = n;
	s->defs++;
}

static int ex_run(struct shell *s, struct node *n) {
	if (!n)
		return 0;
	if (shell_interrupted && s->interactive && !s->subshell) {
		if (s->ctl == CTL_NONE) {
			s->ctl = CTL_INTR;
			s->ctl_n = 130;
		}
		return 130;
	}
	s->line = n->line;
	s->col = n->col;
	int st = 0;
	switch (n->kind) {
	case NODE_CMD:
		st = ex_cmd(s, n);
		break;
	case NODE_ASSIGN:
		st = ex_assign(s, n);
		break;
	case NODE_PIPE:
		st = ex_leaf(s, n, ex_pipe(s, n));
		break;
	case NODE_AND:
	case NODE_OR:
		st = ex_caught(s, n->a);
		if (s->ctl == CTL_NONE && (st == 0) == (n->kind == NODE_AND))
			st = ex_run(s, n->b);
		break;
	case NODE_NOT:
		st = ex_caught(s, n->a);
		if (s->ctl == CTL_NONE)
			st = !st;
		break;
	case NODE_SEQ:
		for (struct node *c = n->a; c; c = c->next) {
			st = ex_run(s, c);
			if (s->ctl != CTL_NONE)
				break;
		}
		break;
	case NODE_BG:
		st = ex_bg(s, n);
		break;
	case NODE_SUBSHELL:
		st = ex_leaf(s, n, ex_subshell(s, n));
		break;
	case NODE_FN:
		ex_define(s, n);
		break;
	case NODE_CASE:
		break;
	default:
		st = ex_compound(s, n);
		break;
	}
	s->status = st;
	return st;
}

static struct kept *ex_parse(struct shell *s, const char *src, size_t len,
                             struct node **prog) {
	struct kept *k = xmalloc(sizeof *k);
	arena_init(&k->arena);
	k->next = NULL;
	struct parse_error pe;
	*prog = parse_program(&k->arena, src, len, &pe);
	if (!*prog) {
		s->line = pe.line;
		s->col = pe.col;
		shell_error(s, "%s", pe.msg);
		arena_free(&k->arena);
		free(k);
		return NULL;
	}
	return k;
}

static void ex_keep(struct shell *s, struct kept *k, unsigned long defs) {
	if (s->defs != defs) {
		k->next = s->kept;
		s->kept = k;
	} else {
		arena_free(&k->arena);
		free(k);
	}
}

int shell_run(struct shell *s, const char *src, size_t len) {
	struct node *prog;
	struct kept *k = ex_parse(s, src, len, &prog);
	if (!k)
		return s->status = 2;
	unsigned long defs = s->defs;
	int st = ex_run(s, prog);
	switch (s->ctl) {
	case CTL_EXIT:
		st = s->ctl_n;
		break;
	case CTL_ABORT:
		s->line = s->fail_line;
		s->col = s->fail_col;
		shell_error(s, "stopped: unchecked failure with status %d", st);
		break;
	case CTL_INTR:
		st = s->ctl_n;
		s->ctl = CTL_NONE;
		if (st == 130 && s->interactive)
			fputc('\n', stderr);
		shell_interrupted = 0;
		break;
	default:
		s->ctl = CTL_NONE;
		break;
	}
	s->status = st;
	ex_keep(s, k, defs);
	return st;
}

int shell_done(struct shell *s) {
	return s->ctl == CTL_EXIT || s->ctl == CTL_ABORT;
}

int shell_eval(struct shell *s, const char *src, size_t len,
               struct frame *frame) {
	if (s->nesting >= NESTING_MAX) {
		shell_error(s, "eval and source nested too deeply");
		return 1;
	}
	int line = s->line, col = s->col;
	struct node *prog;
	struct kept *k = ex_parse(s, src, len, &prog);
	if (!k) {
		s->line = line;
		s->col = col;
		return 2;
	}
	unsigned long defs = s->defs;
	struct frame *pf = s->frame;
	if (frame)
		s->frame = frame;
	s->nesting++;
	int st = ex_run(s, prog);
	s->nesting--;
	s->frame = pf;
	ex_keep(s, k, defs);
	s->line = line;
	s->col = col;
	return st;
}

int shell_cd(struct shell *s, const char *dir, int print) {
	struct var *pv = var_find(&s->vars, "PWD");
	const char *pwd =
	    pv && pv->val.n == 1 && pv->val.v[0][0] == '/' ? pv->val.v[0] : NULL;
	char *old = pwd ? xstrdup(pwd) : getcwd(NULL, 0);
	char *target;
	if (dir[0] == '/' || !old) {
		target = xstrdup(dir);
	} else {
		target = xmalloc(strlen(old) + strlen(dir) + 2);
		sprintf(target, "%s/%s", old, dir);
	}
	char *canon = target[0] == '/' ? str_path_clean(target) : NULL;
	free(target);
	if (!canon || chdir(canon) < 0) {
		free(canon);
		canon = NULL;
		if (chdir(dir) < 0) {
			shell_error(s, "cd: %s: %s", dir, strerror(errno));
			free(old);
			return 1;
		}
		canon = getcwd(NULL, 0);
		if (!canon)
			canon = xstrdup(dir);
	}
	if (old)
		shell_export(s, "OLDPWD", old);
	shell_export(s, "PWD", canon);
	if (print) {
		struct obuf b = {0};
		ob_adds(&b, canon);
		ob_add(&b, '\n');
		shell_out(b.s, b.n);
		ob_free(&b);
	}
	free(canon);
	free(old);
	return 0;
}

void shell_reap(struct shell *s) {
	for (size_t i = 0; i < s->nbg;) {
		int ws;
		pid_t r = waitpid(s->bg[i], &ws, WNOHANG);
		if (r == s->bg[i] || (r < 0 && errno == ECHILD)) {
			s->bg[i] = s->bg[--s->nbg];
			continue;
		}
		i++;
	}
}

void shell_init(struct shell *s, char *const *envp) {
	memset(s, 0, sizeof *s);
	s->tty = -1;
	vars_init(&s->vars);
	vars_import(&s->vars, envp);
	s->pid = (long)getpid();
	s->top.name = "hermit";
	s->frame = &s->top;
	struct var *pwd = var_find(&s->vars, "PWD");
	int ok = 0;
	if (pwd && pwd->val.n == 1 && pwd->val.v[0][0] == '/') {
		struct stat a, b;
		ok = stat(pwd->val.v[0], &a) == 0 && stat(".", &b) == 0 &&
		     a.st_dev == b.st_dev && a.st_ino == b.st_ino;
	}
	if (!ok) {
		char *cwd = getcwd(NULL, 0);
		if (cwd)
			shell_export(s, "PWD", cwd);
		free(cwd);
	}
}

void shell_free(struct shell *s) {
	vars_free(&s->vars);
	while (s->funcs) {
		struct func *f = s->funcs;
		s->funcs = f->next;
		free(f->name);
		free(f);
	}
	while (s->abbrs) {
		struct abbr *a = s->abbrs;
		s->abbrs = a->next;
		free(a->name);
		free(a->value);
		free(a);
	}
	while (s->kept) {
		struct kept *k = s->kept;
		s->kept = k->next;
		arena_free(&k->arena);
		free(k);
	}
	while (s->jobs) {
		struct job *j = s->jobs;
		s->jobs = j->next;
		job_free(j);
	}
	if (s->tty >= 0)
		close(s->tty);
	free(s->prompt);
	s->prompt = NULL;
	free(s->bg);
	s->bg = NULL;
	s->nbg = s->capbg = 0;
}
