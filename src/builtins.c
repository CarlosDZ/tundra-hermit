#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#include "builtins.h"
#include "exec.h"
#include "jobs.h"
#include "strops.h"

#define SOURCE_MAX (64 << 20)

static struct job *bi_job(struct shell *s, const char *who, const char *spec);

static int bi_num(const char *s, long *out) {
	char *end;
	errno = 0;
	long v = strtol(s, &end, 10);
	if (!*s || *end || errno)
		return -1;
	*out = v;
	return 0;
}

static int bi_print(struct obuf *b) {
	int rc = shell_out(b->s ? b->s : "", b->n);
	ob_free(b);
	return rc < 0 ? 1 : 0;
}

static int bi_true(struct shell *s, int argc, char **argv) {
	(void)s, (void)argc, (void)argv;
	return 0;
}

static int bi_false(struct shell *s, int argc, char **argv) {
	(void)s, (void)argc, (void)argv;
	return 1;
}

static int bi_echo(struct shell *s, int argc, char **argv) {
	(void)s;
	int nl = 1, esc = 0, i = 1;
	for (; i < argc; i++) {
		const char *a = argv[i];
		if (a[0] != '-' || !a[1] || strspn(a + 1, "neE") != strlen(a + 1))
			break;
		for (const char *p = a + 1; *p; p++) {
			if (*p == 'n')
				nl = 0;
			else
				esc = *p == 'e';
		}
	}
	struct obuf b = {0};
	for (int k = i; k < argc; k++) {
		if (k > i)
			ob_add(&b, ' ');
		if (!esc) {
			ob_adds(&b, argv[k]);
		} else if (str_unescape(&b, argv[k])) {
			nl = 0;
			break;
		}
	}
	if (nl)
		ob_add(&b, '\n');
	return bi_print(&b);
}

static int bi_cd(struct shell *s, int argc, char **argv) {
	if (argc > 2) {
		shell_error(s, "cd: too many arguments");
		return 2;
	}
	if (argc == 1 || strcmp(argv[1], "-") == 0) {
		const char *name = argc == 1 ? "HOME" : "OLDPWD";
		struct var *x = var_find(&s->vars, name);
		if (!x || x->val.n != 1 || !x->val.v[0][0]) {
			shell_error(s, "cd: %s is not set", name);
			return 1;
		}
		return shell_cd(s, x->val.v[0], argc == 2);
	}
	return shell_cd(s, argv[1], 0);
}

static int bi_pwd(struct shell *s, int argc, char **argv) {
	int phys = 0;
	for (int i = 1; i < argc; i++) {
		if (strcmp(argv[i], "-P") == 0) {
			phys = 1;
		} else if (strcmp(argv[i], "-L") != 0) {
			shell_error(s, "pwd: unknown option %s", argv[i]);
			return 2;
		}
	}
	struct var *x = var_find(&s->vars, "PWD");
	struct obuf b = {0};
	if (!phys && x && x->val.n == 1 && x->val.v[0][0] == '/') {
		ob_adds(&b, x->val.v[0]);
	} else {
		char *cwd = getcwd(NULL, 0);
		if (!cwd) {
			shell_error(s, "pwd: %s", strerror(errno));
			return 1;
		}
		ob_adds(&b, cwd);
		free(cwd);
	}
	ob_add(&b, '\n');
	return bi_print(&b);
}

static int bi_code(struct shell *s, const char *name, int argc, char **argv,
                   int *code) {
	*code = s->status;
	if (argc > 2) {
		shell_error(s, "%s: too many arguments", name);
		return -1;
	}
	long v;
	if (argc == 2) {
		if (bi_num(argv[1], &v) < 0) {
			shell_error(s, "%s: %s is not a number", name, argv[1]);
			return -1;
		}
		*code = (int)(v & 255);
	}
	return 0;
}

static int bi_exit(struct shell *s, int argc, char **argv) {
	int code;
	if (bi_code(s, "exit", argc, argv, &code) < 0)
		return 2;
	if (s->jobctl) {
		jobs_poll(s);
		jobs_notify(s);
	}
	if (s->jobctl && s->jobs) {
		if (!s->exit_armed) {
			jobs_warn(s);
			s->exit_warn = 1;
			return s->status;
		}
		jobs_hangup(s);
	}
	s->ctl = CTL_EXIT;
	s->ctl_n = code;
	return code;
}

static int bi_return(struct shell *s, int argc, char **argv) {
	if (!s->calls && !s->sourcing) {
		shell_error(s, "return: not in a function");
		return 2;
	}
	int code;
	if (bi_code(s, "return", argc, argv, &code) < 0)
		return 2;
	s->ctl = CTL_RETURN;
	s->ctl_n = code;
	return code;
}

static int bi_loop(struct shell *s, int argc, char **argv) {
	if (!s->loops) {
		shell_error(s, "%s: not in a loop", argv[0]);
		return 2;
	}
	long n = 1;
	if (argc > 2 || (argc == 2 && (bi_num(argv[1], &n) < 0 || n < 1))) {
		shell_error(s, "%s: needs a positive number", argv[0]);
		return 2;
	}
	s->ctl = argv[0][0] == 'b' ? CTL_BREAK : CTL_CONTINUE;
	s->ctl_n = n > s->loops ? s->loops : (int)n;
	return 0;
}

static int bi_cmp_str(const void *a, const void *b) {
	return strcmp(*(char *const *)a, *(char *const *)b);
}

static int bi_export(struct shell *s, int argc, char **argv) {
	if (argc == 1) {
		char **env = vars_environ(&s->vars);
		size_t n = 0;
		while (env[n])
			n++;
		qsort(env, n, sizeof *env, bi_cmp_str);
		struct obuf b = {0};
		for (size_t i = 0; i < n; i++) {
			ob_adds(&b, env[i]);
			ob_add(&b, '\n');
		}
		vars_environ_free(env);
		return bi_print(&b);
	}
	int st = 0;
	for (int i = 1; i < argc; i++) {
		char *eq = strchr(argv[i], '=');
		if (eq) {
			*eq = '\0';
			char *val[] = {eq + 1};
			if (var_set(&s->vars, argv[i], val, 1, SCOPE_EXPORT) < 0) {
				shell_error(s, "export: cannot export %s", argv[i]);
				st = 1;
			}
			*eq = '=';
			continue;
		}
		struct var *x = var_find(&s->vars, argv[i]);
		if (x) {
			x->exported = 1;
		} else if (var_set(&s->vars, argv[i], NULL, 0, SCOPE_EXPORT) < 0) {
			shell_error(s, "export: cannot export %s", argv[i]);
			st = 1;
		}
	}
	return st;
}

static void bi_unset_fn(struct shell *s, const char *name) {
	for (struct func **pp = &s->funcs; *pp; pp = &(*pp)->next) {
		if (strcmp((*pp)->name, name) == 0) {
			struct func *f = *pp;
			*pp = f->next;
			free(f->name);
			free(f);
			return;
		}
	}
}

static int bi_unset(struct shell *s, int argc, char **argv) {
	int mode = 0, i = 1;
	for (; i < argc && argv[i][0] == '-'; i++) {
		if (strcmp(argv[i], "--") == 0) {
			i++;
			break;
		}
		if (strcmp(argv[i], "-f") == 0) {
			mode = 'f';
		} else if (strcmp(argv[i], "-v") == 0) {
			mode = 'v';
		} else {
			shell_error(s, "unset: unknown option %s", argv[i]);
			return 2;
		}
	}
	for (; i < argc; i++) {
		if (mode == 'f')
			bi_unset_fn(s, argv[i]);
		else if (var_unset(&s->vars, argv[i]) < 0 && !mode)
			bi_unset_fn(s, argv[i]);
	}
	return 0;
}

static int bi_eval(struct shell *s, int argc, char **argv) {
	struct obuf b = {0};
	for (int i = 1; i < argc; i++) {
		if (i > 1)
			ob_add(&b, ' ');
		ob_adds(&b, argv[i]);
	}
	int st = shell_eval(s, b.s ? b.s : "", b.n, NULL);
	ob_free(&b);
	return st;
}

static int bi_read_file(struct shell *s, const char *path, struct obuf *b) {
	int fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0) {
		shell_error(s, "%s: %s", path, strerror(errno));
		return -1;
	}
	char buf[8192];
	for (;;) {
		ssize_t r = read(fd, buf, sizeof buf);
		if (r < 0 && errno == EINTR)
			continue;
		if (r < 0) {
			shell_error(s, "%s: %s", path, strerror(errno));
			close(fd);
			return -1;
		}
		if (r == 0)
			break;
		if (b->n + (size_t)r > SOURCE_MAX) {
			shell_error(s, "%s: file too large", path);
			close(fd);
			return -1;
		}
		ob_addn(b, buf, (size_t)r);
	}
	close(fd);
	return 0;
}

static int bi_source(struct shell *s, int argc, char **argv) {
	if (argc < 2) {
		shell_error(s, "%s: a file is needed", argv[0]);
		return 2;
	}
	struct obuf b = {0};
	if (bi_read_file(s, argv[1], &b) < 0)
		return 1;
	struct frame fr = {s->frame ? s->frame->name : "hermit", argv + 2,
	                   (size_t)(argc - 2)};
	const char *script = s->script;
	s->script = argv[1];
	s->sourcing++;
	int st = shell_eval(s, b.s ? b.s : "", b.n, argc > 2 ? &fr : NULL);
	s->sourcing--;
	s->script = script;
	if (s->ctl == CTL_RETURN) {
		st = s->ctl_n;
		s->ctl = CTL_NONE;
	}
	ob_free(&b);
	return st;
}

static int bi_exec(struct shell *s, int argc, char **argv) {
	if (argc == 1) {
		s->keep_redirs = 1;
		return 0;
	}
	return shell_exec(s, argv + 1);
}

static int bi_describe(struct shell *s, const char *name, int verbose,
                       struct obuf *b) {
	char path[PATH_MAX];
	const char *what = NULL;
	if (shell_func(s, name))
		what = "a function";
	else if (builtin_find(name))
		what = "a builtin";
	if (what) {
		ob_adds(b, name);
		if (verbose) {
			ob_adds(b, " is ");
			ob_adds(b, what);
		}
	} else if (strchr(name, '/')
	               ? access(name, X_OK) == 0
	               : shell_find_path(s, name, path, sizeof path) == 0) {
		if (verbose) {
			ob_adds(b, name);
			ob_adds(b, " is ");
		}
		ob_adds(b, strchr(name, '/') ? name : path);
	} else {
		if (verbose)
			shell_error(s, "%s: not found", name);
		return 1;
	}
	ob_add(b, '\n');
	return 0;
}

static int bi_command(struct shell *s, int argc, char **argv) {
	int i = 1, v = 0;
	for (; i < argc && argv[i][0] == '-' && argv[i][1]; i++) {
		if (strcmp(argv[i], "--") == 0) {
			i++;
			break;
		}
		for (const char *p = argv[i] + 1; *p; p++) {
			if (*p == 'v' || *p == 'V') {
				v = *p;
			} else if (*p != 'p') {
				shell_error(s, "command: unknown option -%c", *p);
				return 2;
			}
		}
	}
	if (i >= argc)
		return 0;
	if (!v)
		return shell_call(s, argv + i, (size_t)(argc - i), 1);
	struct obuf b = {0};
	int st = 0;
	for (; i < argc; i++)
		st |= bi_describe(s, argv[i], v == 'V', &b);
	if (bi_print(&b))
		return 1;
	return st;
}

static int bi_type(struct shell *s, int argc, char **argv) {
	struct obuf b = {0};
	int st = 0;
	for (int i = 1; i < argc; i++)
		st |= bi_describe(s, argv[i], 1, &b);
	if (bi_print(&b))
		return 1;
	return st;
}

static int bi_builtin(struct shell *s, int argc, char **argv) {
	if (argc < 2)
		return 0;
	const struct builtin *b = builtin_find(argv[1]);
	if (!b) {
		shell_error(s, "builtin: %s is not a builtin", argv[1]);
		return 1;
	}
	return b->fn(s, argc - 1, argv + 1);
}

static int bi_read(struct shell *s, int argc, char **argv) {
	int i = 1;
	for (; i < argc && argv[i][0] == '-'; i++) {
		if (strcmp(argv[i], "--") == 0) {
			i++;
			break;
		}
		if (strcmp(argv[i], "-r") != 0) {
			shell_error(s, "read: unknown option %s", argv[i]);
			return 2;
		}
	}
	if (i >= argc) {
		shell_error(s, "read: a variable name is needed");
		return 2;
	}
	for (int k = i; k < argc; k++) {
		if (!var_valid_name(argv[k])) {
			shell_error(s, "read: bad variable name %s", argv[k]);
			return 2;
		}
	}
	struct obuf line = {0};
	int got = 0;
	for (;;) {
		char c;
		ssize_t r = read(STDIN_FILENO, &c, 1);
		if (r < 0 && errno == EINTR) {
			if (shell_interrupted)
				break;
			continue;
		}
		if (r <= 0)
			break;
		got = 1;
		if (c == '\n')
			break;
		ob_add(&line, c);
	}
	if (!got) {
		ob_free(&line);
		return 1;
	}
	const char *p = line.s ? line.s : "";
	int st = 0;
	if (argc - i == 1) {
		char *v[] = {(char *)p};
		st = shell_setvar(s, argv[i], v, 1) < 0;
	} else {
		for (int k = i; k < argc && !st; k++) {
			while (*p == ' ' || *p == '\t')
				p++;
			const char *end = p + strlen(p);
			if (k + 1 < argc) {
				end = p + strcspn(p, " \t");
			} else {
				while (end > p && (end[-1] == ' ' || end[-1] == '\t'))
					end--;
			}
			char *field = strndup(p, (size_t)(end - p));
			if (!field)
				return 1;
			char *v[] = {field};
			st = shell_setvar(s, argv[k], v, 1) < 0;
			free(field);
			p = end;
		}
	}
	if (st)
		shell_error(s, "read: cannot assign");
	ob_free(&line);
	return st;
}

static int bi_shift(struct shell *s, int argc, char **argv) {
	long n = 1;
	if (argc > 2 || (argc == 2 && (bi_num(argv[1], &n) < 0 || n < 0))) {
		shell_error(s, "shift: needs a number");
		return 2;
	}
	struct frame *f = s->frame;
	if (!f || (size_t)n > f->nargs) {
		shell_error(s, "shift: not enough arguments");
		return 1;
	}
	f->args += n;
	f->nargs -= (size_t)n;
	return 0;
}

static int bi_wait_job(struct shell *s, struct job *j) {
	int fg = j->fg;
	j->fg = 0;
	job_wait(s, j);
	j->fg = fg;
	if (j->state == JOB_STOPPED)
		return 128 + SIGTSTP;
	int st = job_status(j);
	jobs_remove(s, j);
	return st;
}

static int bi_wait_jobs(struct shell *s, int argc, char **argv) {
	jobs_poll(s);
	if (argc == 1) {
		struct job *j = s->jobs;
		while (j) {
			struct job *next = j->next;
			if (j->state == JOB_RUNNING)
				bi_wait_job(s, j);
			j = next;
		}
		return 0;
	}
	int st = 0;
	for (int i = 1; i < argc; i++) {
		struct job *j;
		if (argv[i][0] == '%') {
			j = bi_job(s, "wait", argv[i]);
		} else {
			long pid;
			if (bi_num(argv[i], &pid) < 0 || pid <= 0) {
				shell_error(s, "wait: %s is not a process id", argv[i]);
				return 2;
			}
			j = jobs_of_pid(s, (pid_t)pid);
		}
		st = j ? bi_wait_job(s, j) : 127;
	}
	return st;
}

static int bi_wait(struct shell *s, int argc, char **argv) {
	if (s->jobctl)
		return bi_wait_jobs(s, argc, argv);
	if (argc == 1) {
		while (s->nbg > 0) {
			pid_t pid = s->bg[--s->nbg];
			shell_wait(s, pid);
		}
		return 0;
	}
	int st = 0;
	for (int i = 1; i < argc; i++) {
		long pid;
		if (bi_num(argv[i], &pid) < 0 || pid <= 0) {
			shell_error(s, "wait: %s is not a process id", argv[i]);
			return 2;
		}
		size_t k = 0;
		while (k < s->nbg && s->bg[k] != (pid_t)pid)
			k++;
		if (k == s->nbg) {
			st = 127;
			continue;
		}
		s->bg[k] = s->bg[--s->nbg];
		st = shell_wait(s, (pid_t)pid);
	}
	return st;
}

static void bi_quote(struct obuf *b, const char *v) {
	ob_add(b, '\'');
	for (; *v; v++) {
		if (*v == '\'')
			ob_adds(b, "''");
		else
			ob_add(b, *v);
	}
	ob_add(b, '\'');
}

static int bi_alias(struct shell *s, int argc, char **argv) {
	struct obuf b = {0};
	int st = 0;
	if (argc == 1) {
		for (struct abbr *a = s->abbrs; a; a = a->next) {
			ob_adds(&b, "alias ");
			ob_adds(&b, a->name);
			ob_add(&b, '=');
			bi_quote(&b, a->value);
			ob_add(&b, '\n');
		}
		return bi_print(&b);
	}
	for (int i = 1; i < argc; i++) {
		char *eq = strchr(argv[i], '=');
		size_t nl = eq ? (size_t)(eq - argv[i]) : strlen(argv[i]);
		struct abbr *a = s->abbrs;
		while (a && (strlen(a->name) != nl || strncmp(a->name, argv[i], nl)))
			a = a->next;
		if (!eq) {
			if (!a) {
				shell_error(s, "alias: %s: not found", argv[i]);
				st = 1;
				continue;
			}
			ob_adds(&b, "alias ");
			ob_adds(&b, a->name);
			ob_add(&b, '=');
			bi_quote(&b, a->value);
			ob_add(&b, '\n');
			continue;
		}
		if (nl == 0 || memchr(argv[i], '/', nl)) {
			shell_error(s, "alias: bad name %.*s", (int)nl, argv[i]);
			st = 1;
			continue;
		}
		if (!a) {
			a = xmalloc(sizeof *a);
			a->name = strndup(argv[i], nl);
			if (!a->name)
				arena_oom();
			a->value = NULL;
			a->next = s->abbrs;
			s->abbrs = a;
		}
		free(a->value);
		a->value = xstrdup(eq + 1);
	}
	if (bi_print(&b))
		return 1;
	return st;
}

static int bi_umask(struct shell *s, int argc, char **argv) {
	if (argc == 1) {
		mode_t m = umask(0);
		umask(m);
		char buf[16];
		snprintf(buf, sizeof buf, "%04o\n", (unsigned)m);
		return shell_out(buf, strlen(buf)) < 0;
	}
	char *end;
	unsigned long m = strtoul(argv[1], &end, 8);
	if (argc > 2 || !*argv[1] || *end || m > 0777) {
		shell_error(s, "umask: needs an octal mode");
		return 2;
	}
	umask((mode_t)m);
	return 0;
}

static int bi_kill_list(struct shell *s, int argc, char **argv) {
	struct obuf b = {0};
	if (argc > 2) {
		long n;
		if (bi_num(argv[2], &n) < 0) {
			shell_error(s, "kill: %s is not a number", argv[2]);
			return 2;
		}
		const char *name = sig_name(n > 128 ? (int)n - 128 : (int)n);
		if (!name) {
			shell_error(s, "kill: %s is not a signal", argv[2]);
			return 1;
		}
		ob_adds(&b, name);
		ob_add(&b, '\n');
		return bi_print(&b);
	}
	for (int sig = 1; sig < 65; sig++) {
		const char *name = sig_name(sig);
		if (!name)
			continue;
		if (b.n)
			ob_add(&b, ' ');
		ob_adds(&b, name);
	}
	ob_add(&b, '\n');
	return bi_print(&b);
}

static struct job *bi_job(struct shell *s, const char *who, const char *spec) {
	if (!s->jobctl) {
		shell_error(s, "%s: there is no job control", who);
		return NULL;
	}
	jobs_poll(s);
	int err;
	struct job *j = job_find(s->jobs, s->cur_job, s->prev_job, spec, &err);
	if (!j)
		shell_error(s, "%s: %s: %s", who, spec ? spec : "%+",
		            err == -2 ? "more than one job matches" : "no such job");
	return j;
}

static int bi_kill(struct shell *s, int argc, char **argv) {
	int sig = SIGTERM, i = 1;
	if (i < argc && strcmp(argv[i], "-l") == 0)
		return bi_kill_list(s, argc, argv);
	if (i < argc &&
	    (strcmp(argv[i], "-s") == 0 || strcmp(argv[i], "-n") == 0)) {
		if (i + 1 >= argc || (sig = sig_number(argv[i + 1])) < 0) {
			shell_error(s, "kill: bad signal");
			return 2;
		}
		i += 2;
	} else if (i < argc && strcmp(argv[i], "--") == 0) {
		i++;
	} else if (i < argc && argv[i][0] == '-' && argv[i][1]) {
		if ((sig = sig_number(argv[i] + 1)) < 0) {
			shell_error(s, "kill: %s is not a signal", argv[i] + 1);
			return 2;
		}
		i++;
	}
	if (i < argc && strcmp(argv[i], "--") == 0)
		i++;
	if (i >= argc) {
		shell_error(s, "kill: usage: kill [-s signal | -signal] pid...");
		return 2;
	}
	int st = 0;
	for (; i < argc; i++) {
		if (argv[i][0] == '%') {
			struct job *j = bi_job(s, "kill", argv[i]);
			if (!j) {
				st = 1;
				continue;
			}
			if (killpg(j->pgid, sig) < 0) {
				shell_error(s, "kill: %s: %s", argv[i], strerror(errno));
				st = 1;
			} else if (j->state == JOB_STOPPED &&
			           (sig == SIGTERM || sig == SIGHUP)) {
				killpg(j->pgid, SIGCONT);
			}
			continue;
		}
		long pid;
		if (bi_num(argv[i], &pid) < 0) {
			shell_error(s, "kill: %s is not a process id", argv[i]);
			st = 1;
			continue;
		}
		if (kill((pid_t)pid, sig) < 0) {
			shell_error(s, "kill: %ld: %s", pid, strerror(errno));
			st = 1;
		}
	}
	return st;
}

static int bi_jobs(struct shell *s, int argc, char **argv) {
	int pids = 0;
	for (int i = 1; i < argc; i++) {
		if (strcmp(argv[i], "-p") != 0) {
			shell_error(s, "jobs: unknown option %s", argv[i]);
			return 2;
		}
		pids = 1;
	}
	if (!s->jobctl)
		return 0;
	jobs_poll(s);
	struct obuf b = {0};
	for (struct job *j = s->jobs; j; j = j->next) {
		if (pids) {
			char buf[32];
			snprintf(buf, sizeof buf, "%ld\n", (long)j->pgid);
			ob_adds(&b, buf);
		} else {
			job_describe(j, j->id == s->cur_job ? '+' : 0, &b);
		}
		j->changed = 0;
	}
	struct job *j = s->jobs;
	while (j) {
		struct job *next = j->next;
		if (j->state == JOB_DONE)
			jobs_remove(s, j);
		j = next;
	}
	return bi_print(&b);
}

static int bi_fg(struct shell *s, int argc, char **argv) {
	if (argc > 2) {
		shell_error(s, "fg: too many arguments");
		return 2;
	}
	struct job *j = bi_job(s, "fg", argc == 2 ? argv[1] : NULL);
	if (!j)
		return 1;
	return jobs_continue(s, j, 1);
}

static int bi_bg(struct shell *s, int argc, char **argv) {
	int st = 0;
	for (int i = 1; i < argc || i == 1; i++) {
		struct job *j = bi_job(s, "bg", i < argc ? argv[i] : NULL);
		if (!j || jobs_continue(s, j, 0))
			st = 1;
		if (argc == 1)
			break;
	}
	return st;
}

static int bi_lines(void *ctx, struct strlist *out) {
	(void)ctx;
	struct obuf b = {0};
	char buf[8192];
	for (;;) {
		ssize_t r = read(STDIN_FILENO, buf, sizeof buf);
		if (r < 0 && errno == EINTR && !shell_interrupted)
			continue;
		if (r < 0 && errno != EBADF) {
			ob_free(&b);
			return -1;
		}
		if (r <= 0)
			break;
		ob_addn(&b, buf, (size_t)r);
	}
	size_t start = 0;
	for (size_t i = 0; i < b.n; i++) {
		if (b.s[i] == '\n') {
			sl_push(out, b.s + start, i - start);
			start = i + 1;
		}
	}
	if (start < b.n)
		sl_push(out, b.s + start, b.n - start);
	ob_free(&b);
	return 0;
}

static int bi_string(struct shell *s, int argc, char **argv) {
	struct strlist out = {0};
	char err[256];
	int st = str_string(argc, argv, isatty(STDIN_FILENO) ? NULL : bi_lines,
	                    NULL, &out, err, sizeof err);
	if (err[0])
		shell_error(s, "string: %s", err);
	struct obuf b = {0};
	for (size_t i = 0; i < out.n; i++) {
		ob_adds(&b, out.v[i]);
		ob_add(&b, '\n');
	}
	sl_free(&out);
	if (bi_print(&b))
		return 1;
	return st;
}

static int bi_count(struct shell *s, int argc, char **argv) {
	(void)s, (void)argv;
	char buf[32];
	snprintf(buf, sizeof buf, "%d\n", argc - 1);
	return shell_out(buf, strlen(buf)) < 0;
}

static const struct builtin builtins[] = {
    {".", bi_source},      {":", bi_true},          {"alias", bi_alias},
    {"bg", bi_bg},         {"break", bi_loop},      {"builtin", bi_builtin},
    {"cd", bi_cd},         {"command", bi_command}, {"continue", bi_loop},
    {"count", bi_count},   {"echo", bi_echo},       {"eval", bi_eval},
    {"exec", bi_exec},     {"exit", bi_exit},       {"export", bi_export},
    {"false", bi_false},   {"fg", bi_fg},           {"jobs", bi_jobs},
    {"kill", bi_kill},     {"pwd", bi_pwd},         {"read", bi_read},
    {"return", bi_return}, {"shift", bi_shift},     {"source", bi_source},
    {"string", bi_string}, {"true", bi_true},       {"type", bi_type},
    {"umask", bi_umask},   {"unset", bi_unset},     {"wait", bi_wait},
};

static int bi_cmp(const void *key, const void *elem) {
	return strcmp(key, ((const struct builtin *)elem)->name);
}

const struct builtin *builtin_find(const char *name) {
	return bsearch(name, builtins, sizeof builtins / sizeof builtins[0],
	               sizeof builtins[0], bi_cmp);
}

const char *builtin_name(size_t i) {
	return i < sizeof builtins / sizeof builtins[0] ? builtins[i].name : NULL;
}
