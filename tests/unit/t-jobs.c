#include "arena.c"
#include "arith.c"
#include "builtins.c"
#include "exec.c"
#include "expand.c"
#include "jobs.c"
#include "parse.c"
#include "strops.c"
#include "test.h"
#include "trust.c"
#include "vars.c"

static struct job *mk(int id, const char *text, int nproc) {
	struct job *j = job_new(text, 0);
	j->id = id;
	for (int i = 0; i < nproc; i++)
		job_add_pid(j, 100 * id + i);
	return j;
}

static const char *desc(struct job *j, int mark) {
	static char out[256];
	struct obuf b = {0};
	job_describe(j, mark, &b);
	snprintf(out, sizeof out, "%s", b.s ? b.s : "");
	ob_free(&b);
	return out;
}

static void t_record(void) {
	struct job *j = mk(1, "a | b", 2);
	CHECK(j->state == JOB_RUNNING, "a new job runs");
	job_record(j, 100, W_STOPCODE(SIGTSTP));
	CHECK(j->state == JOB_RUNNING, "one stopped process is not enough");
	job_record(j, 101, W_STOPCODE(SIGTSTP));
	CHECK(j->state == JOB_STOPPED && j->changed, "all stopped is stopped");
	j->changed = 0;
	job_record(j, 100, 0xffff);
	CHECK(j->state == JOB_RUNNING && j->changed, "a continue runs it again");
	job_record(j, 100, W_EXITCODE(0, 0));
	job_record(j, 101, W_STOPCODE(SIGTTIN));
	CHECK(j->state == JOB_STOPPED, "the live ones decide");
	job_record(j, 101, W_EXITCODE(3, 0));
	CHECK(j->state == JOB_DONE && job_status(j) == 3, "done with the status");
	job_record(j, 999, W_EXITCODE(1, 0));
	CHECK(job_status(j) == 3, "an unknown pid changes nothing");
	job_free(j);
}

static void t_status(void) {
	struct job *j = mk(1, "yes | head", 2);
	job_record(j, 100, W_EXITCODE(0, SIGPIPE));
	job_record(j, 101, W_EXITCODE(0, 0));
	CHECK(job_status(j) == 0, "SIGPIPE before the last does not count");
	job_free(j);
	j = mk(1, "a | b | c", 3);
	job_record(j, 100, W_EXITCODE(2, 0));
	job_record(j, 101, W_EXITCODE(4, 0));
	job_record(j, 102, W_EXITCODE(0, 0));
	CHECK(job_status(j) == 4, "the rightmost failure wins");
	job_free(j);
	j = mk(1, "cat", 1);
	job_record(j, 100, W_EXITCODE(0, SIGINT));
	CHECK(job_status(j) == 130 && j->sigint, "SIGINT is 130 and noted");
	job_free(j);
}

static void t_describe(void) {
	struct job *j = mk(2, "sleep 3", 1);
	CHECK(strcmp(desc(j, '+'), "[2]+ running  sleep 3\n") == 0, "running");
	job_record(j, 200, W_STOPCODE(SIGTSTP));
	CHECK(strcmp(desc(j, 0), "[2]  stopped  sleep 3\n") == 0, "stopped");
	job_record(j, 200, W_EXITCODE(0, SIGTERM));
	CHECK(strcmp(desc(j, 0), "[2]  killed (TERM)  sleep 3\n") == 0,
	      "killed by a signal");
	job_free(j);
	j = mk(3, "make", 1);
	job_record(j, 300, W_EXITCODE(2, 0));
	CHECK(strcmp(desc(j, 0), "[3]  failed (status 2)  make\n") == 0, "failed");
	job_free(j);
	j = mk(4, "true", 1);
	job_record(j, 400, W_EXITCODE(0, 0));
	CHECK(strcmp(desc(j, 0), "[4]  done  true\n") == 0, "done");
	job_free(j);
}

static void t_find(void) {
	struct job *a = mk(1, "sleep 10", 1), *b = mk(2, "vim notes", 1),
	           *c = mk(3, "sleep 20", 1);
	a->next = b;
	b->next = c;
	int err;
	CHECK(job_find(a, 3, 2, NULL, &err) == c, "no spec is the current job");
	CHECK(job_find(a, 3, 2, "%%", &err) == c, "%% is the current job");
	CHECK(job_find(a, 3, 2, "%+", &err) == c, "%+ is the current job");
	CHECK(job_find(a, 3, 2, "%-", &err) == b, "%- is the previous job");
	CHECK(job_find(a, 3, 2, "%1", &err) == a, "%1 is job 1");
	CHECK(job_find(a, 3, 2, "2", &err) == b, "a bare number is a job");
	CHECK(job_find(a, 3, 2, "%vim", &err) == b, "%vim matches the start");
	CHECK(!job_find(a, 3, 2, "%sleep", &err) && err == -2,
	      "two matches are an error");
	CHECK(!job_find(a, 3, 2, "%9", &err) && err == -1, "%9 does not exist");
	CHECK(!job_find(a, 3, 2, "%x1", &err) && err == -1, "%x1 does not exist");
	CHECK(!job_find(NULL, 0, 0, NULL, &err) && err == -1,
	      "no jobs, no current job");
	job_free(a);
	job_free(b);
	job_free(c);
}

static void t_signals(void) {
	CHECK(sig_number("TERM") == SIGTERM && sig_number("sigkill") == SIGKILL,
	      "signal names, with or without SIG");
	CHECK(sig_number("9") == 9 && sig_number("65") == -1 &&
	          sig_number("NOPE") == -1,
	      "signal numbers and bad names");
	CHECK(strcmp(sig_name(SIGHUP), "HUP") == 0 && !sig_name(0),
	      "names of signals");
}

static void t_table(void) {
	struct shell s;
	memset(&s, 0, sizeof s);
	struct job *a = mk(0, "a", 1), *b = mk(0, "b", 1), *c = mk(0, "c", 1);
	jobs_add(&s, a);
	jobs_add(&s, b);
	CHECK(a->id == 1 && b->id == 2 && s.cur_job == 2 && s.prev_job == 1,
	      "new jobs take the next id and become current");
	jobs_remove(&s, b);
	CHECK(s.cur_job == 1, "removing the current job falls back");
	jobs_add(&s, c);
	CHECK(c->id == 2 && s.cur_job == 2 && s.prev_job == 1,
	      "ids continue after the highest");
	jobs_remove(&s, a);
	jobs_remove(&s, c);
	CHECK(!s.jobs && s.cur_job == 0, "an empty table has no current job");
}

int main(void) {
	t_record();
	t_status();
	t_describe();
	t_find();
	t_signals();
	t_table();
	return test_summary();
}
