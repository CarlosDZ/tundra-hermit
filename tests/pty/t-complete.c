#include "test.h"

#include "pty.h"

static void put_file(const char *path, const char *text, int mode) {
	FILE *f = fopen(path, "w");
	if (!f) {
		perror("fopen error");
		exit(1);
	}
	fputs(text, f);
	fclose(f);
	chmod(path, (mode_t)mode);
}

static void sh(const char *fmt, const char *arg) {
	char cmd[1024];
	snprintf(cmd, sizeof cmd, fmt, arg, arg, arg);
	if (system(cmd) != 0) {
		fprintf(stderr, "failed: %s\n", cmd);
		exit(1);
	}
}

static void setup(void) {
	const char *h = pty_home();
	sh("mkdir -p '%s/.config/tundra/hermit-complete' '%s/man/man1' "
	   "'%s/bin'",
	   h);
	char path[512];
	snprintf(path, sizeof path,
	         "cp complete/git '%s/.config/tundra/"
	         "hermit-complete/git'",
	         h);
	if (system(path) != 0)
		exit(1);
	snprintf(path, sizeof path, "%s/man/man1/hermit-demo.1", h);
	put_file(path,
	         ".TH HERMIT-DEMO 1\n.SH OPTIONS\n.TP\n\\fB\\-v\\fR, "
	         "\\fB\\-\\-verbose\\fR\nTell more.\n.TP\n\\fB\\-\\-version\\fR\n"
	         "Print the version.\n",
	         0644);
	sh("gzip -f '%s/man/man1/hermit-demo.1'", h);
	snprintf(path, sizeof path, "%s/bin/hermit-demo", h);
	put_file(path, "#!/bin/sh\nexit 0\n", 0755);
	snprintf(path, sizeof path, "%s/bin/hermit-loose", h);
	put_file(path, "#!/bin/sh\nexit 0\n", 0755);
	snprintf(path, sizeof path,
	         "%s/.config/tundra/hermit-complete/hermit-loose", h);
	put_file(path, "sub = trusted-sub\n", 0666);
	snprintf(path, sizeof path, "%s/man", h);
	setenv("MANPATH", path, 1);
	char newpath[4096];
	snprintf(newpath, sizeof newpath, "%s/bin:%s", h, getenv("PATH"));
	setenv("PATH", newpath, 1);
}

int main(void) {
	setup();
	struct term t;
	CHECK(term_open(&t) == 0, "hermit starts on a terminal");
	ready(&t);
	send(&t, "git ch\t");
	CHECK(expect(&t, "checkout", 5000) && expect(&t, "cherry-pick", 5000),
	      "git ch + Tab offers checkout and cherry-pick");
	send(&t, "\t\x15");
	pause_ms(200);
	send(&t, "hermit-demo --ve\t");
	CHECK(expect(&t, "--verbose  Tell more", 5000) &&
	          expect(&t, "--version  Print the version", 5000),
	      "a program without a file completes its options from its man page");
	send(&t, "\x0a\t\x15");
	pause_ms(200);
	send(&t, "hermit-loose t\t");
	pause_ms(500);
	term_read(&t, 300);
	CHECK(!strstr(t.buf + t.pos, "trusted-sub"),
	      "a completion file others can write is not read");
	send(&t, "\x15");
	char path[512];
	snprintf(path, sizeof path,
	         "%s/.config/tundra/hermit-complete/hermit-loose", pty_home());
	chmod(path, 0644);
	pause_ms(200);
	send(&t, "hermit-loose t\t");
	CHECK(expect(&t, "trusted-sub", 5000),
	      "it is read once only its owner can write it");
	send(&t, "\x15"
	         "exit\r");
	term_wait(&t);
	term_close(&t);
	return test_summary();
}
