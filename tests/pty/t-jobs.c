#include "test.h"

#include "pty.h"

static int gone(long pid) {
	for (int i = 0; i < 60; i++) {
		char path[64], st[256];
		snprintf(path, sizeof path, "/proc/%ld/stat", pid);
		FILE *f = fopen(path, "r");
		if (!f)
			return 1;
		size_t r = fread(st, 1, sizeof st - 1, f);
		fclose(f);
		st[r] = '\0';
		char *p = strrchr(st, ')');
		if (p && p[1] == ' ' && p[2] == 'Z')
			return 1;
		pause_ms(50);
	}
	return 0;
}

static void stop_and_resume(void) {
	struct term t;
	CHECK(term_open(&t) == 0, "hermit starts on a terminal");
	CHECK(expect(&t, "> ", 5000) != NULL, "it shows a prompt");
	send(&t, "sleep 2; echo after\n");
	pause_ms(300);
	send(&t, "\x1a");
	CHECK(expect(&t, "[1]+ stopped  sleep 2\n", 5000) != NULL,
	      "Ctrl+Z stops the sleep");
	send(&t, "jobs\n");
	CHECK(expect(&t, "[1]+ stopped  sleep 2\n", 5000) != NULL,
	      "jobs lists it as stopped");
	send(&t, "bg\n");
	CHECK(expect(&t, "[1] sleep 2 &\n", 5000) != NULL, "bg continues it");
	send(&t, "jobs\n");
	CHECK(expect(&t, "[1]+ running  sleep 2\n", 5000) != NULL,
	      "jobs lists it as running");
	send(&t, "fg\n");
	CHECK(expect(&t, "sleep 2\n", 5000) != NULL, "fg names it");
	send(&t, "echo st=$status\n");
	CHECK(expect(&t, "st=0\n", 8000) != NULL,
	      "it comes back and ends with status 0");
	CHECK(!strstr(t.buf, "\nafter"), "the rest of the stopped line is dropped");
	send(&t, "exit\n");
	term_close(&t);
}

static void interrupt(void) {
	struct term t;
	term_open(&t);
	expect(&t, "> ", 5000);
	send(&t, "sleep 5; echo no\n");
	pause_ms(300);
	send(&t, "\x03");
	expect(&t, "> ", 5000);
	send(&t, "echo st=$status\n");
	CHECK(expect(&t, "st=130\n", 5000) != NULL,
	      "Ctrl+C ends the job with status 130");
	CHECK(!strstr(t.buf, "\nno"), "Ctrl+C drops the rest of the line");
	send(&t, "while true { }\n");
	pause_ms(300);
	send(&t, "\x03");
	expect(&t, "> ", 5000);
	send(&t, "echo st=$status\n");
	CHECK(expect(&t, "st=130\n", 5000) != NULL,
	      "Ctrl+C ends a loop of the shell itself");
	send(&t, "exit\n");
	term_close(&t);
}

static void terminal_reader(void) {
	struct term t;
	term_open(&t);
	expect(&t, "> ", 5000);
	send(&t, "cat &\n");
	pause_ms(300);
	send(&t, "\n");
	CHECK(expect(&t, "[1]+ stopped  cat\n", 5000) != NULL,
	      "a background job that reads the terminal stops");
	send(&t, "kill %1\n");
	pause_ms(300);
	send(&t, "\n");
	CHECK(expect(&t, "[1]+ killed (TERM)  cat\n", 5000) != NULL,
	      "kill %1 ends the stopped job");
	send(&t, "exit\n");
	term_close(&t);
}

static void hangup(void) {
	struct term t;
	term_open(&t);
	expect(&t, "> ", 5000);
	send(&t, "sleep 30 &\n");
	long job = expect_num(&t, "[1] ");
	send(&t, "sleep 31 &detach\n");
	send(&t, "echo $((1000 + 1))x$!\n");
	long det = expect_num(&t, "1001x");
	CHECK(job > 0 && det > 0, "the job and the detached command start");
	int ws = term_close(&t);
	CHECK(ws != -1 && WIFSIGNALED(ws) && WTERMSIG(ws) == SIGHUP,
	      "closing the terminal hangs up hermit");
	CHECK(job > 0 && gone(job), "the job gets SIGHUP");
	CHECK(det > 0 && !gone(det), "the detached command lives on");
	if (det > 0)
		kill((pid_t)det, SIGKILL);
}

static void exit_twice(void) {
	struct term t;
	term_open(&t);
	expect(&t, "> ", 5000);
	send(&t, "sleep 30 &\n");
	long job = expect_num(&t, "[1] ");
	send(&t, "exit\n");
	CHECK(expect(&t, "there are jobs", 5000) != NULL,
	      "exit warns about the jobs");
	send(&t, "exit\n");
	int ws = term_wait(&t);
	term_close(&t);
	CHECK(ws != -1 && WIFEXITED(ws), "a second exit leaves");
	CHECK(job > 0 && gone(job), "and closes the jobs");
}

int main(void) {
	stop_and_resume();
	interrupt();
	terminal_reader();
	hangup();
	exit_twice();
	return test_summary();
}
