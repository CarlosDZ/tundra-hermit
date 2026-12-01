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

static void setup(void) {
	const char *h = pty_home();
	char cmd[1024], path[512];
	snprintf(cmd, sizeof cmd,
	         "mkdir -p '%s/.config/tundra/hermit-fn' '%s/repo' && cd '%s/repo' "
	         "&& git init -q -b main",
	         h, h, h);
	if (system(cmd) != 0)
		exit(1);
	snprintf(path, sizeof path, "%s/.config/tundra/hermit", h);
	put_file(path,
	         "abbr {\n\tgco = git checkout\n}\nenv {\n\tGREETING = hola\n}\n",
	         0644);
	snprintf(path, sizeof path, "%s/.config/tundra/hermit-fn/greet", h);
	put_file(path, "fn greet {\n\techo hi-$GREETING\n}\n", 0644);
	snprintf(path, sizeof path, "%s/.config/tundra/hermit-fn/loose", h);
	put_file(path, "fn loose {\n\techo loose-ran\n}\n", 0666);
}

int main(void) {
	setup();
	struct term t;
	CHECK(term_open(&t) == 0, "hermit starts on a terminal");
	ready(&t);
	char cmd[512];
	snprintf(cmd, sizeof cmd, "cd '%s/repo'\r", pty_home());
	send(&t, cmd);
	CHECK(expect(&t, "~/repo (main) >> ", 5000) != NULL,
	      "the prompt shows the branch in a repo");
	pause_ms(100);
	send(&t, "gco ");
	CHECK(expect(&t, "git checkout ", 5000) != NULL,
	      "gco + Space gives git checkout");
	send(&t, "\x15");
	pause_ms(100);
	send(&t, "greet\r");
	CHECK(expect(&t, "\nhi-hola\n", 5000) != NULL,
	      "a function file runs, with the environment of the configuration");
	ready(&t);
	char path[512];
	snprintf(path, sizeof path, "%s/.config/tundra/hermit-fn/greet",
	         pty_home());
	put_file(path, "fn greet {\n\techo changed\n}\n", 0644);
	send(&t, "greet\r");
	CHECK(expect(&t, "\nhi-hola\n", 5000) != NULL,
	      "the function is read the first time it is called");
	ready(&t);
	send(&t, "loose\r");
	CHECK(expect(&t, "ignored", 5000) != NULL,
	      "a function file others can write is not read");
	CHECK(!strstr(t.buf, "\nloose-ran"), "and does not run");
	ready(&t);
	send(&t, "alias ll='echo from-ll'\r");
	ready(&t);
	send(&t, "ll ");
	CHECK(expect(&t, "echo from-ll ", 5000) != NULL,
	      "a pasted alias makes an abbreviation");
	send(&t, "\r");
	CHECK(expect(&t, "\nfrom-ll\n", 5000) != NULL, "that runs expanded");
	ready(&t);
	send(&t, "sh -c 'echo env-$GREETING'\r");
	CHECK(expect(&t, "\nenv-hola\n", 5000) != NULL,
	      "the configuration exports its variables");
	ready(&t);
	send(&t, "false\r");
	ready(&t);
	CHECK(strstr(t.raw, "\x1b]133;A") && strstr(t.raw, "\x1b]133;B") &&
	          strstr(t.raw, "\x1b]133;C") && strstr(t.raw, "\x1b]133;D;0") &&
	          strstr(t.raw, "\x1b]133;D;1"),
	      "the prompt and each command are marked with OSC 133");
	send(&t, "exit\r");
	term_wait(&t);
	term_close(&t);
	return test_summary();
}
