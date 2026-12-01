#ifndef HERMIT_EXEC_H
#define HERMIT_EXEC_H

#include <signal.h>
#include <stddef.h>
#include <sys/types.h>
#include <termios.h>

#include "arena.h"
#include "ast.h"
#include "expand.h"
#include "strops.h"
#include "vars.h"

enum ctl {
	CTL_NONE,
	CTL_BREAK,
	CTL_CONTINUE,
	CTL_RETURN,
	CTL_EXIT,
	CTL_ABORT,
	CTL_INTR,
};

struct func {
	char *name;
	struct node *def;
	struct func *next;
};

struct abbr {
	char *name, *value;
	struct abbr *next;
};

struct job;

struct kept {
	struct arena arena;
	struct kept *next;
};

struct shell {
	struct vars vars;
	struct frame top;
	struct frame *frame;
	int status;
	int strict;
	int interactive;
	int subshell;
	long pid, last_bg;
	struct func *funcs;
	struct abbr *abbrs;
	struct kept *kept;
	unsigned long defs;
	enum ctl ctl;
	int ctl_n;
	int loops;
	int calls;
	int sourcing;
	int nesting;
	int keep_redirs;
	struct scope *prefix_scope;
	struct node *tail;
	const char *script;
	pid_t *bg;
	size_t nbg, capbg;
	int line, col;
	int fail_line, fail_col;
	int jobctl;
	int tty;
	pid_t pgid;
	struct termios tmodes;
	struct job *jobs;
	int cur_job, prev_job;
	int exit_warn, exit_armed;
	char *prompt;
};

extern volatile sig_atomic_t shell_interrupted;

void shell_init(struct shell *s, char *const *envp);
void shell_free(struct shell *s);
void shell_signals(struct shell *s);
int shell_run(struct shell *s, const char *src, size_t len);
int shell_done(struct shell *s);
void shell_error(struct shell *s, const char *fmt, ...)
    __attribute__((format(printf, 2, 3)));

int shell_eval(struct shell *s, const char *src, size_t len,
               struct frame *frame);
int shell_call(struct shell *s, char **argv, size_t argc, int skip_fn);
int shell_exec(struct shell *s, char **argv);
struct func *shell_func(struct shell *s, const char *name);
int shell_find_path(struct shell *s, const char *name, char *buf, size_t n);
int shell_cd(struct shell *s, const char *dir, int print);
void shell_export(struct shell *s, const char *name, const char *val);
int shell_setvar(struct shell *s, const char *name, char *const *vals,
                 size_t n);
void shell_reap(struct shell *s);
int shell_wait(struct shell *s, pid_t pid);
int shell_out(const char *buf, size_t n);
int shell_glob_matches(struct shell *s, const char *text);
int shell_capture(struct shell *s, const char *text, struct obuf *out,
                  int timeout_ms);
void shell_abbr(struct shell *s, const char *name, const char *value);
const char *shell_abbr_find(struct shell *s, const char *name);
struct func *shell_autoload(struct shell *s, const char *name);
int shell_fn_file(struct shell *s, const char *name, struct obuf *path);

#endif
