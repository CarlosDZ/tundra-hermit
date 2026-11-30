#ifndef HERMIT_CLI_H
#define HERMIT_CLI_H

#include <stdio.h>

enum cli_mode {
	CLI_TERMINAL,
	CLI_STDIN,
	CLI_SCRIPT,
	CLI_STRING,
	CLI_VERSION,
	CLI_HELP,
	CLI_USAGE
};

struct cli {
	const char *text;
	const char *script;
	const char *name;
	char **args;
	int nargs;
};

enum cli_mode cli_parse(int argc, char **argv, int stdin_tty, struct cli *c);
void cli_usage(FILE *f);

#endif
