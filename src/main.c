#include <errno.h>
#include <fcntl.h>
#include <locale.h>
#include <pwd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/utsname.h>
#include <unistd.h>

#include "cli.h"
#include "config.h"
#include "exec.h"
#include "jobs.h"
#include "line.h"
#include "parse.h"
#include "prompt.h"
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

static void config_load(struct shell *s) {
	struct conf c = {0};
	conf_load_file("/etc/tundra/hermit", &c);
	struct var *home = var_find(&s->vars, "HOME");
	if (home && home->val.n && home->val.v[0][0]) {
		struct obuf p = {0};
		ob_adds(&p, home->val.v[0]);
		ob_adds(&p, "/.config/tundra/hermit");
		conf_load_file(p.s, &c);
		ob_free(&p);
	}
	if (c.prompt) {
		free(s->prompt);
		s->prompt = xstrdup(c.prompt);
	}
	for (size_t i = 0; i < c.abbr_names.n; i++)
		shell_abbr(s, c.abbr_names.v[i], c.abbr_values.v[i]);
	for (size_t i = 0; i < c.env_names.n; i++)
		shell_export(s, c.env_names.v[i], c.env_values.v[i]);
	conf_free(&c);
}

static int prompt_fn(void *ctx, const char *name, struct obuf *out) {
	return shell_capture(ctx, name, out, 1000) < 0 ? -1 : 0;
}

static const char *first(struct shell *s, const char *name) {
	struct var *x = var_find(&s->vars, name);
	return x && x->val.n ? x->val.v[0] : NULL;
}

static const char *user_name(void) {
	static char name[64];
	if (!name[0]) {
		struct passwd *pw = getpwuid(geteuid());
		if (pw && pw->pw_name[0])
			snprintf(name, sizeof name, "%s", pw->pw_name);
		else
			snprintf(name, sizeof name, "%u", (unsigned)geteuid());
	}
	return name;
}

static void make_prompt(struct shell *s, struct obuf *out) {
	struct obuf dir = {0}, git = {0};
	struct utsname u;
	const char *pwd = first(s, "PWD");
	prompt_dir(pwd, first(s, "HOME"), &dir);
	int branch = git_branch(pwd, &git) == 0;
	struct prompt_in in = {dir.s,
	                       branch ? git.s : NULL,
	                       s->status,
	                       prompt_fn,
	                       s,
	                       user_name(),
	                       uname(&u) == 0 ? u.nodename : NULL,
	                       geteuid() == 0};
	out->n = 0;
	prompt_expand(s->prompt ? s->prompt : PROMPT_DEFAULT, &in, out);
	ob_add(out, '\0');
	out->n--;
	ob_free(&dir);
	ob_free(&git);
}

static int repl(struct shell *s) {
	struct line l;
	line_init(&l, getenv("HOME"));
	line_cmdfile(&l, s);
	struct obuf text = {0}, prompt = {0};
	for (;;) {
		if (s->jobctl) {
			jobs_poll(s);
			jobs_notify(s);
		} else {
			shell_reap(s);
		}
		make_prompt(s, &prompt);
		int r = line_read(&l, s, prompt.s, &text);
		if (r == LINE_CANCEL)
			continue;
		if (r == LINE_EOF) {
			if (s->jobctl && s->jobs && !s->exit_warn) {
				jobs_warn(s);
				s->exit_warn = 1;
				continue;
			}
			if (s->jobctl)
				jobs_hangup(s);
			break;
		}
		s->exit_armed = s->exit_warn;
		s->exit_warn = 0;
		shell_run(s, text.s, text.n);
		if (shell_done(s))
			break;
	}
	line_free(&l);
	ob_free(&text);
	ob_free(&prompt);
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
		config_load(&s);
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
