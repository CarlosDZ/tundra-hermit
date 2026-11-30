#include <stdio.h>
#include <unistd.h>

#include "cli.h"

int main(int argc, char **argv) {
	struct cli c;
	switch (cli_parse(argc, argv, isatty(STDIN_FILENO), &c)) {
	case CLI_VERSION:
		printf("tundra-hermit %s\n", TUNDRA_HERMIT_VERSION);
		return 0;
	case CLI_HELP:
		cli_usage(stdout);
		return 0;
	case CLI_USAGE:
		cli_usage(stderr);
		return 2;
	case CLI_TERMINAL:
	case CLI_STDIN:
	case CLI_SCRIPT:
	case CLI_STRING:
		break;
	}
	fprintf(stderr, "hermit: no shell yet\n");
	return 1;
}
