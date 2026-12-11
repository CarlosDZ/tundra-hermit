#include "test.h"

#include "pty.h"

#define ESC_KITTY "\x1b[27u"

static char runtime[512], arg_file[512];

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

static void sh(const char *cmd) {
	if (system(cmd) != 0) {
		fprintf(stderr, "failed: %s\n", cmd);
		exit(1);
	}
}

static void with_path(const char *dir) {
	static char *base;
	if (!base)
		base = strdup(getenv("PATH"));
	char path[4096];
	snprintf(path, sizeof path, "%s:%s", dir, base);
	setenv("PATH", path, 1);
}

static void setup(void) {
	const char *h = pty_home();
	char cmd[2048];
	snprintf(cmd, sizeof cmd,
	         "mkdir -p '%s/fake' '%s/real' '%s/run' '%s/man' "
	         "'%s/.local/share/tundra/tome' && chmod 700 '%s/run'",
	         h, h, h, h, h, h);
	sh(cmd);
	snprintf(runtime, sizeof runtime, "%s/run", h);
	snprintf(arg_file, sizeof arg_file, "%s/line-arg", h);
	setenv("XDG_RUNTIME_DIR", runtime, 1);
	snprintf(cmd, sizeof cmd, "%s/man", h);
	setenv("MANPATH", cmd, 1);
	snprintf(cmd, sizeof cmd, "%s/fake/tome", h);
	put_file(cmd,
	         "#!/bin/sh\n"
	         "if [ \"$1\" = --line ]; then\n"
	         "\tprintf '%s' \"$2\" > \"$HOME/line-arg\"\n"
	         "\tprintf 'echo two <word>\\n' > \"$HERMIT_LINE\"\n"
	         "\texit 0\n"
	         "fi\n"
	         "if [ \"$1\" = evil ]; then\n"
	         "\tprintf 'echo evil' > \"$HOME/evil\"\n"
	         "\tln -s \"$HOME/evil\" \"$HERMIT_LINE\"\n"
	         "\texit 0\n"
	         "fi\n"
	         "printf 'echo picked <word>' > \"$HERMIT_LINE\"\n",
	         0755);
}

static int arg_is(const char *want) {
	char got[256] = "";
	FILE *f = fopen(arg_file, "r");
	if (f) {
		size_t n = fread(got, 1, sizeof got - 1, f);
		got[n] = '\0';
		fclose(f);
	}
	if (!strcmp(got, want))
		return 1;
	printf("# tome got \"%s\", want \"%s\"\n", got, want);
	return 0;
}

static int leftovers(void) {
	char cmd[700];
	snprintf(cmd, sizeof cmd, "ls '%s' | grep -q hermit-line", runtime);
	return system(cmd) == 0;
}

static void fake(void) {
	char dir[512];
	snprintf(dir, sizeof dir, "%s/fake", pty_home());
	with_path(dir);
	struct term t;
	CHECK(term_open(&t) == 0, "hermit starts on a terminal");
	ready(&t);
	send(&t, "echo $HERMIT_LINE\r");
	CHECK(expect(&t, "/run/hermit-line.", 5000) != NULL,
	      "hermit exports the path of its command file");
	ready(&t);
	send(&t, "tome sudo\r");
	CHECK(expect(&t, "echo picked <word>", 5000) != NULL,
	      "what tome leaves is in the next line");
	pause_ms(100);
	send(&t, "it\r");
	CHECK(expect(&t, "\npicked it\n", 5000) != NULL,
	      "and typing replaces its first mark");
	ready(&t);
	send(&t, "LANG=C echo one | cat");
	pause_ms(100);
	send(&t, ESC_KITTY);
	send(&t, "0?");
	CHECK(expect(&t, "LANG=C echo two <word> | cat", 5000) != NULL &&
	          arg_is("echo one"),
	      "? hands the command to tome and takes its answer");
	pause_ms(100);
	send(&t, "three\r");
	CHECK(expect(&t, "\ntwo three\n", 5000) != NULL,
	      "with the cursor on its mark");
	ready(&t);
	send(&t, "/bin/echo one");
	pause_ms(100);
	send(&t, ESC_KITTY);
	send(&t, "?");
	CHECK(expect(&t, "/bin/echo two <word>", 5000) != NULL &&
	          arg_is("/bin/echo one"),
	      "a command given by its path keeps it");
	pause_ms(100);
	send(&t, "\x03");
	ready(&t);
	send(&t, "tome evil\r");
	pause_ms(300);
	send(&t, "echo ok\r");
	CHECK(expect(&t, "\nok\n", 5000) && !strstr(t.buf, "echo evil"),
	      "a link in place of the file is not read");
	ready(&t);
	send(&t, "exit\r");
	int ws = term_wait(&t);
	CHECK(ws >= 0 && !leftovers(), "the file goes away with hermit");
	term_close(&t);
}

static void real(void) {
	const char *bin =
	    getenv("TOME_BIN") ? getenv("TOME_BIN") : "../tundra-tome/tome";
	char abs[4096], data[4096], cmd[16384];
	if (access(bin, X_OK) < 0 || !realpath(bin, abs)) {
		printf("# skip: no tome at %s\n", bin);
		return;
	}
	snprintf(data, sizeof data, "%s", abs);
	char *slash = strrchr(data, '/');
	snprintf(slash, sizeof data - (size_t)(slash - data),
	         "/tests/sys/data/tomes/greet.tome");
	const char *h = pty_home();
	snprintf(cmd, sizeof cmd,
	         "ln -sf '%s' '%s/real/tome' && cp '%s' "
	         "'%s/.local/share/tundra/tome/greet.tome' && chmod 644 "
	         "'%s/.local/share/tundra/tome/greet.tome'",
	         abs, h, data, h, h);
	sh(cmd);
	snprintf(cmd, sizeof cmd, "%s/real", h);
	with_path(cmd);
	struct term t;
	CHECK(term_open(&t) == 0, "hermit starts with the real tome");
	ready(&t);
	send(&t, "tome greet\r");
	CHECK(expect(&t, "say a word", 10000) != NULL, "tome opens its cover");
	pause_ms(200);
	send(&t, "izork\r");
	CHECK(expect(&t, "echo zork", 5000) != NULL,
	      "Enter in tome leaves the command in hermit's line");
	pause_ms(100);
	send(&t, "\r");
	CHECK(expect(&t, "\nzork\n", 5000) != NULL, "and it runs from there");
	ready(&t);
	send(&t, "greet -n quux");
	pause_ms(100);
	send(&t, ESC_KITTY);
	send(&t, "?");
	CHECK(expect(&t, "say a word", 10000) != NULL,
	      "? opens the tome of the line");
	pause_ms(200);
	send(&t, "\r");
	CHECK(expect(&t, "echo -n quux", 5000) != NULL,
	      "with the line loaded, and Enter gives it back");
	pause_ms(100);
	send(&t, "\x03");
	ready(&t);
	send(&t, "exit\r");
	term_wait(&t);
	term_close(&t);
}

int main(void) {
	setup();
	fake();
	real();
	return test_summary();
}
