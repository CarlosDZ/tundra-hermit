#ifndef HERMIT_JOBS_H
#define HERMIT_JOBS_H

#include <stddef.h>
#include <sys/types.h>
#include <termios.h>

#include "strops.h"

struct shell;

enum job_state { JOB_RUNNING, JOB_STOPPED, JOB_DONE };

struct job {
	int id;
	pid_t pgid;
	pid_t *pids;
	int *sts;
	unsigned char *stop;
	size_t n, cap;
	enum job_state state;
	int fg;
	int changed;
	int sigint;
	char *text;
	struct termios tmodes;
	int have_tmodes;
	struct job *next;
};

const char *sig_name(int sig);
int sig_number(const char *name);

struct job *job_new(const char *text, int fg);
void job_free(struct job *j);
void job_add_pid(struct job *j, pid_t pid);
void job_record(struct job *j, pid_t pid, int ws);
int job_status(const struct job *j);
struct job *job_find(struct job *list, int cur, int prev, const char *spec,
                     int *err);
void job_describe(const struct job *j, int mark, struct obuf *b);

int jobs_init(struct shell *s);
int job_wait(struct shell *s, struct job *j);
int job_foreground(struct shell *s, struct job *j);
void jobs_add(struct shell *s, struct job *j);
void jobs_remove(struct shell *s, struct job *j);
struct job *jobs_of_pid(struct shell *s, pid_t pid);
void jobs_poll(struct shell *s);
void jobs_notify(struct shell *s);
void jobs_warn(struct shell *s);
void jobs_hangup(struct shell *s);
int jobs_continue(struct shell *s, struct job *j, int fg);

#endif
