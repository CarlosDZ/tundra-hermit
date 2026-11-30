#include "cli.c"
#include "test.h"

static struct cli c;

static enum cli_mode parse(char **argv, int tty) {
	int argc = 0;
	while (argv[argc])
		argc++;
	return cli_parse(argc, argv, tty, &c);
}

int main(void) {
	char *none[] = {"hermit", NULL};
	CHECK(parse(none, 1) == CLI_TERMINAL && c.nargs == 0 &&
	          strcmp(c.name, "hermit") == 0,
	      "no arguments on a terminal is interactive");
	CHECK(parse(none, 0) == CLI_STDIN && c.nargs == 0,
	      "no arguments without a terminal reads standard input");

	char *version[] = {"hermit", "--version", NULL};
	CHECK(parse(version, 1) == CLI_VERSION, "--version");
	char *help[] = {"hermit", "-h", NULL};
	CHECK(parse(help, 1) == CLI_HELP, "-h");

	char *script[] = {"hermit", "build.hm", "-v", "x", NULL};
	CHECK(parse(script, 1) == CLI_SCRIPT && strcmp(c.script, "build.hm") == 0 &&
	          strcmp(c.name, "build.hm") == 0 && c.nargs == 2 &&
	          c.args == script + 2,
	      "a script keeps its own arguments, options included");

	char *str[] = {"hermit", "-c", "echo $1", "name", "a", "b", NULL};
	CHECK(parse(str, 1) == CLI_STRING && strcmp(c.text, "echo $1") == 0 &&
	          strcmp(c.name, "name") == 0 && c.nargs == 2 && c.args == str + 4,
	      "-c takes the command, its name and its arguments");
	char *bare[] = {"hermit", "-c", "true", NULL};
	CHECK(parse(bare, 0) == CLI_STRING && strcmp(c.name, "hermit") == 0 &&
	          c.nargs == 0,
	      "-c without a name is named hermit");
	char *empty[] = {"hermit", "-c", "", NULL};
	CHECK(parse(empty, 1) == CLI_STRING && strcmp(c.text, "") == 0,
	      "-c accepts an empty command");

	char *dash[] = {"hermit", "--", "-weird", NULL};
	CHECK(parse(dash, 1) == CLI_SCRIPT && strcmp(c.script, "-weird") == 0,
	      "-- ends the options");
	char *onlydash[] = {"hermit", "--", NULL};
	CHECK(parse(onlydash, 1) == CLI_TERMINAL, "-- alone is interactive");

	char *missing[] = {"hermit", "-c", NULL};
	CHECK(parse(missing, 1) == CLI_USAGE, "-c without a command is usage");
	char *unknown[] = {"hermit", "-x", NULL};
	CHECK(parse(unknown, 1) == CLI_USAGE, "an unknown option too");
	char *stdin_dash[] = {"hermit", "-", NULL};
	CHECK(parse(stdin_dash, 1) == CLI_USAGE, "a lone - too");
	char *late[] = {"hermit", "--version", "x", NULL};
	CHECK(parse(late, 1) == CLI_USAGE, "--version takes nothing after it");

	return test_summary();
}
