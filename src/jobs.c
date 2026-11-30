#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>

#include "exec.h"
#include "jobs.h"

static const struct {
	const char *name;
	int sig;
} sigs[] = {
    {"HUP", SIGHUP},       {"INT", SIGINT},   {"QUIT", SIGQUIT},
    {"ILL", SIGILL},       {"TRAP", SIGTRAP}, {"ABRT", SIGABRT},
    {"BUS", SIGBUS},       {"FPE", SIGFPE},   {"KILL", SIGKILL},
    {"USR1", SIGUSR1},     {"SEGV", SIGSEGV}, {"USR2", SIGUSR2},
    {"PIPE", SIGPIPE},     {"ALRM", SIGALRM}, {"TERM", SIGTERM},
    {"CHLD", SIGCHLD},     {"CONT", SIGCONT}, {"STOP", SIGSTOP},
    {"TSTP", SIGTSTP},     {"TTIN", SIGTTIN}, {"TTOU", SIGTTOU},
    {"URG", SIGURG},       {"XCPU", SIGXCPU}, {"XFSZ", SIGXFSZ},
    {"VTALRM", SIGVTALRM}, {"PROF", SIGPROF}, {"WINCH", SIGWINCH},
    {"IO", SIGIO},         {"PWR", SIGPWR},   {"SYS", SIGSYS},
};

const char *sig_name(int sig) {
	for (size_t i = 0; i < sizeof sigs / sizeof sigs[0]; i++)
		if (sigs[i].sig == sig)
			return sigs[i].name;
	return NULL;
}

int sig_number(const char *name) {
	if (isdigit((unsigned char)*name)) {
		char *end;
		long n = strtol(name, &end, 10);
		return *end || n > 64 ? -1 : (int)n;
	}
	if (strncasecmp(name, "SIG", 3) == 0)
		name += 3;
	for (size_t i = 0; i < sizeof sigs / sizeof sigs[0]; i++)
		if (strcasecmp(name, sigs[i].name) == 0)
			return sigs[i].sig;
	return -1;
}

struct job *job_new(const char *text, int fg) {
	struct job *j = xmalloc(sizeof *j);
	memset(j, 0, sizeof *j);
	j->text = xstrdup(text);
	j->fg = fg;
	return j;
}

void job_free(struct job *j) {
	free(j->pids);
	free(j->sts);
	free(j->stop);
	free(j->text);
	free(j);
}

void job_add_pid(struct job *j, pid_t pid) {
	if (j->n == j->cap) {
		j->cap = j->cap ? j->cap * 2 : 4;
		j->pids = xrealloc(j->pids, j->cap * sizeof *j->pids);
		j->sts = xrealloc(j->sts, j->cap * sizeof *j->sts);
		j->stop = xrealloc(j->stop, j->cap * sizeof *j->stop);
	}
	j->pids[j->n] = pid;
	j->sts[j->n] = -1;
	j->stop[j->n] = 0;
	j->n++;
}

static void job_update(struct job *j) {
	size_t live = 0, stopped = 0;
	for (size_t i = 0; i < j->n; i++) {
		if (j->sts[i] >= 0)
			continue;
		live++;
		stopped += j->stop[i];
	}
	enum job_state st = live == 0         ? JOB_DONE
	                    : stopped == live ? JOB_STOPPED
	                                      : JOB_RUNNING;
	if (st != j->state)
		j->changed = 1;
	j->state = st;
}

void job_record(struct job *j, pid_t pid, int ws) {
	size_t i = 0;
	while (i < j->n && j->pids[i] != pid)
		i++;
	if (i == j->n)
		return;
	if (WIFSTOPPED(ws)) {
		j->stop[i] = 1;
	} else if (WIFCONTINUED(ws)) {
		j->stop[i] = 0;
	} else {
		j->stop[i] = 0;
		if (WIFSIGNALED(ws)) {
			j->sts[i] = 128 + WTERMSIG(ws);
			if (WTERMSIG(ws) == SIGINT)
				j->sigint = 1;
		} else {
			j->sts[i] = WEXITSTATUS(ws);
		}
	}
	job_update(j);
}

int job_status(const struct job *j) {
	for (size_t i = j->n; i-- > 0;) {
		int st = j->sts[i];
		if (st <= 0)
			continue;
		if (i + 1 < j->n && st == 128 + SIGPIPE)
			continue;
		return st;
	}
	return 0;
}

struct job *job_find(struct job *list, int cur, int prev, const char *spec,
                     int *err) {
	*err = 0;
	int id = cur;
	if (spec && *spec == '%')
		spec++;
	if (spec && *spec && strcmp(spec, "%") != 0 && strcmp(spec, "+") != 0) {
		if (strcmp(spec, "-") == 0) {
			id = prev;
		} else if (isdigit((unsigned char)*spec)) {
			char *end;
			long n = strtol(spec, &end, 10);
			id = *end ? -1 : (int)n;
		} else {
			struct job *hit = NULL;
			size_t len = strlen(spec);
			for (struct job *j = list; j; j = j->next) {
				if (strncmp(j->text, spec, len) != 0)
					continue;
				if (hit) {
					*err = -2;
					return NULL;
				}
				hit = j;
			}
			if (!hit)
				*err = -1;
			return hit;
		}
	}
	for (struct job *j = list; j; j = j->next)
		if (j->id == id)
			return j;
	*err = -1;
	return NULL;
}

void job_describe(const struct job *j, int mark, struct obuf *b) {
	char head[64], what[64];
	snprintf(head, sizeof head, "[%d]%c ", j->id, mark ? mark : ' ');
	ob_adds(b, head);
	if (j->state == JOB_RUNNING) {
		ob_adds(b, "running");
	} else if (j->state == JOB_STOPPED) {
		ob_adds(b, "stopped");
	} else {
		int st = job_status(j);
		const char *sn = st > 128 ? sig_name(st - 128) : NULL;
		if (st == 0)
			snprintf(what, sizeof what, "done");
		else if (sn)
			snprintf(what, sizeof what, "killed (%s)", sn);
		else
			snprintf(what, sizeof what, "failed (status %d)", st);
		ob_adds(b, what);
	}
	ob_adds(b, "  ");
	ob_adds(b, j->text);
	ob_add(b, '\n');
}

static void block_hup(sigset_t *old) {
	sigset_t set;
	sigemptyset(&set);
	sigaddset(&set, SIGHUP);
	sigprocmask(SIG_BLOCK, &set, old);
}

static void unblock_hup(sigset_t *old) { sigprocmask(SIG_SETMASK, old, NULL); }

int jobs_init(struct shell *s) {
	int fd = fcntl(STDIN_FILENO, F_DUPFD_CLOEXEC, 10);
	if (fd < 0)
		return -1;
	pid_t pg;
	while ((pg = tcgetpgrp(fd)) != getpgrp()) {
		if (pg < 0) {
			close(fd);
			return -1;
		}
		kill(-getpgrp(), SIGTTIN);
	}
	shell_signals(s);
	pid_t me = getpid();
	if (getpgrp() != me && setpgid(0, me) < 0)
		me = getpgrp();
	if (tcsetpgrp(fd, me) < 0 || tcgetattr(fd, &s->tmodes) < 0) {
		close(fd);
		return -1;
	}
	s->pgid = me;
	s->tty = fd;
	s->jobctl = 1;
	return 0;
}

static void touch(struct shell *s, struct job *j) {
	if (s->cur_job != j->id) {
		s->prev_job = s->cur_job;
		s->cur_job = j->id;
	}
}

void jobs_add(struct shell *s, struct job *j) {
	if (!j->id) {
		int max = 0;
		struct job **tail = &s->jobs;
		for (; *tail; tail = &(*tail)->next)
			if ((*tail)->id > max)
				max = (*tail)->id;
		sigset_t old;
		block_hup(&old);
		j->id = max + 1;
		j->next = NULL;
		*tail = j;
		unblock_hup(&old);
	}
	touch(s, j);
}

void jobs_remove(struct shell *s, struct job *j) {
	sigset_t old;
	block_hup(&old);
	for (struct job **pp = &s->jobs; *pp; pp = &(*pp)->next) {
		if (*pp == j) {
			*pp = j->next;
			break;
		}
	}
	unblock_hup(&old);
	if (s->cur_job == j->id) {
		s->cur_job = s->prev_job;
		s->prev_job = 0;
	} else if (s->prev_job == j->id) {
		s->prev_job = 0;
	}
	for (struct job *k = s->jobs; k; k = k->next) {
		if (!s->cur_job)
			s->cur_job = k->id;
		else if (!s->prev_job && k->id != s->cur_job)
			s->prev_job = k->id;
	}
	job_free(j);
}

struct job *jobs_of_pid(struct shell *s, pid_t pid) {
	for (struct job *j = s->jobs; j; j = j->next)
		for (size_t i = 0; i < j->n; i++)
			if (j->pids[i] == pid)
				return j;
	return NULL;
}

int job_wait(struct shell *s, struct job *j) {
	if (!s->jobctl) {
		for (size_t i = 0; i < j->n; i++) {
			int ws;
			while (j->sts[i] < 0) {
				if (waitpid(j->pids[i], &ws, 0) < 0) {
					if (errno == EINTR)
						continue;
					j->sts[i] = 127;
					job_update(j);
					break;
				}
				job_record(j, j->pids[i], ws);
			}
		}
		return 0;
	}
	while (j->state == JOB_RUNNING) {
		int ws;
		pid_t pid = waitpid(-j->pgid, &ws, WUNTRACED);
		if (pid < 0) {
			if (errno == EINTR)
				continue;
			for (size_t i = 0; i < j->n; i++)
				if (j->sts[i] < 0)
					j->sts[i] = 127;
			job_update(j);
			break;
		}
		job_record(j, pid, ws);
	}
	if (j->fg) {
		tcsetpgrp(s->tty, s->pgid);
		if (j->state == JOB_STOPPED) {
			j->have_tmodes = tcgetattr(s->tty, &j->tmodes) == 0;
			tcsetattr(s->tty, TCSADRAIN, &s->tmodes);
		} else if (job_status(j) > 128) {
			tcsetattr(s->tty, TCSADRAIN, &s->tmodes);
		} else {
			tcgetattr(s->tty, &s->tmodes);
		}
	}
	return j->state == JOB_STOPPED;
}

static void notice(struct job *j, int mark) {
	struct obuf b = {0};
	job_describe(j, mark, &b);
	fputs(b.s, stderr);
	ob_free(&b);
}

int job_foreground(struct shell *s, struct job *j) {
	if (job_wait(s, j)) {
		jobs_add(s, j);
		j->fg = 0;
		j->changed = 0;
		fputc('\n', stderr);
		notice(j, '+');
		if (s->ctl == CTL_NONE) {
			s->ctl = CTL_INTR;
			s->ctl_n = 128 + SIGTSTP;
		}
		return 128 + SIGTSTP;
	}
	int st = job_status(j);
	if (j->sigint && (s->jobctl || shell_interrupted) && s->ctl == CTL_NONE) {
		s->ctl = CTL_INTR;
		s->ctl_n = 130;
	} else if (!j->sigint) {
		shell_interrupted = 0;
	}
	if (j->id)
		jobs_remove(s, j);
	else
		job_free(j);
	return st;
}

void jobs_poll(struct shell *s) {
	int ws;
	pid_t pid;
	while ((pid = waitpid(-1, &ws, WNOHANG | WUNTRACED | WCONTINUED)) > 0) {
		struct job *j = jobs_of_pid(s, pid);
		if (j)
			job_record(j, pid, ws);
	}
}

void jobs_notify(struct shell *s) {
	struct job *j = s->jobs;
	while (j) {
		struct job *next = j->next;
		if (j->changed && j->state != JOB_RUNNING) {
			notice(j, j->id == s->cur_job ? '+' : 0);
			j->changed = 0;
			if (j->state == JOB_DONE)
				jobs_remove(s, j);
		}
		j = next;
	}
}

void jobs_warn(struct shell *s) {
	fprintf(stderr, "hermit: there are jobs; exit again to close them\n");
	struct obuf b = {0};
	for (struct job *j = s->jobs; j; j = j->next)
		job_describe(j, j->id == s->cur_job ? '+' : 0, &b);
	if (b.s)
		fputs(b.s, stderr);
	ob_free(&b);
}

void jobs_hangup(struct shell *s) {
	for (struct job *j = s->jobs; j; j = j->next) {
		killpg(j->pgid, SIGHUP);
		if (j->state == JOB_STOPPED)
			killpg(j->pgid, SIGCONT);
	}
}

int jobs_continue(struct shell *s, struct job *j, int fg) {
	if (fg) {
		fprintf(stderr, "%s\n", j->text);
		j->fg = 1;
		tcsetpgrp(s->tty, j->pgid);
		if (j->have_tmodes)
			tcsetattr(s->tty, TCSADRAIN, &j->tmodes);
	} else {
		fprintf(stderr, "[%d] %s &\n", j->id, j->text);
		touch(s, j);
	}
	for (size_t i = 0; i < j->n; i++)
		j->stop[i] = 0;
	job_update(j);
	j->changed = 0;
	if (killpg(j->pgid, SIGCONT) < 0 && errno != ESRCH) {
		shell_error(s, "%s: %s", fg ? "fg" : "bg", strerror(errno));
		if (fg)
			tcsetpgrp(s->tty, s->pgid);
		return 1;
	}
	return fg ? job_foreground(s, j) : 0;
}
