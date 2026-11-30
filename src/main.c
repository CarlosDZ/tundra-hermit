#include <errno.h>
#include <fcntl.h>
#include <locale.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "cli.h"
#include "exec.h"
#include "jobs.h"
#include "parse.h"
#include "strops.h"

extern char **environ;

static int read_source(const char *path, struct obuf *b) {
	int fd = path ? open(path, O_RDONLY | O_CLOEXEC) : STDIN_FILENO;
	if (fd < 0)
		return -1;
	char buf[8192];
	int rc = 0;
	for (;;) {
		ssize_t r = read(fd, buf, sizeof buf);
		if (r < 0 && errno == EINTR)
			continue;
		if (r < 0)
			rc = -1;
		if (r <= 0)
			break;
		ob_addn(b, buf, (size_t)r);
	}
	if (path) {
		int e = errno;
		close(fd);
		errno = e;
	}
	return rc;
}

static int incomplete(const char *src, size_t len) {
	struct arena a;
	arena_init(&a);
	struct parse_error pe;
	struct node *n = parse_program(&a, src, len, &pe);
	arena_free(&a);
	return !n && pe.incomplete;
}

static int repl(struct shell *s) {
	struct obuf acc = {0};
	char *line = NULL;
	size_t cap = 0;
	for (;;) {
		if (s->jobctl) {
			jobs_poll(s);
			jobs_notify(s);
		} else {
			shell_reap(s);
		}
		fputs(acc.n ? "  " : "> ", stderr);
		shell_interrupted = 0;
		ssize_t n = getline(&line, &cap, stdin);
		if (n < 0) {
			clearerr(stdin);
			if (shell_interrupted) {
				acc.n = 0;
				fputc('\n', stderr);
				continue;
			}
			fputc('\n', stderr);
			if (s->jobctl && s->jobs && !s->exit_warn) {
				jobs_warn(s);
				s->exit_warn = 1;
				continue;
			}
			if (s->jobctl)
				jobs_hangup(s);
			break;
		}
		ob_addn(&acc, line, (size_t)n);
		if (incomplete(acc.s, acc.n))
			continue;
		s->exit_armed = s->exit_warn;
		s->exit_warn = 0;
		shell_run(s, acc.s, acc.n);
		acc.n = 0;
		if (shell_done(s))
			break;
	}
	free(line);
	ob_free(&acc);
	return s->status;
}

int main(int argc, char **argv) {
	struct cli c;
	enum cli_mode mode = cli_parse(argc, argv, isatty(STDIN_FILENO), &c);
	switch (mode) {
	case CLI_VERSION:
		printf("tundra-hermit %s\n", TUNDRA_HERMIT_VERSION);
		return 0;
	case CLI_HELP:
		cli_usage(stdout);
		return 0;
	case CLI_USAGE:
		cli_usage(stderr);
		return 2;
	default:
		break;
	}
	setlocale(LC_CTYPE, "");
	struct shell s;
	shell_init(&s, environ);
	s.top.name = c.name;
	s.top.args = c.args;
	s.top.nargs = (size_t)c.nargs;
	int st = 0;
	if (mode == CLI_STRING) {
		st = shell_run(&s, c.text, strlen(c.text));
	} else if (mode == CLI_TERMINAL) {
		if (jobs_init(&s) < 0)
			shell_signals(&s);
		st = repl(&s);
	} else {
		struct obuf b = {0};
		if (read_source(c.script, &b) < 0) {
			fprintf(stderr, "hermit: %s: %s\n",
			        c.script ? c.script : "standard input", strerror(errno));
			st = 1;
		} else {
			s.strict = 1;
			s.script = c.script;
			st = shell_run(&s, b.s ? b.s : "", b.n);
		}
		ob_free(&b);
	}
	shell_free(&s);
	return st & 255;
}
