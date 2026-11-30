#include <string.h>

#include "cli.h"

static void rest(struct cli *c, int argc, char **argv, int i) {
	c->args = argv + i;
	c->nargs = argc - i;
}

enum cli_mode cli_parse(int argc, char **argv, int stdin_tty, struct cli *c) {
	c->text = NULL;
	c->script = NULL;
	c->name = "hermit";
	rest(c, argc, argv, argc);
	if (argc == 2 && strcmp(argv[1], "--version") == 0)
		return CLI_VERSION;
	if (argc == 2 &&
	    (strcmp(argv[1], "--help") == 0 || strcmp(argv[1], "-h") == 0))
		return CLI_HELP;
	int i = 1;
	if (i < argc && strcmp(argv[i], "-c") == 0) {
		if (i + 1 >= argc)
			return CLI_USAGE;
		c->text = argv[i + 1];
		i += 2;
		if (i < argc)
			c->name = argv[i++];
		rest(c, argc, argv, i);
		return CLI_STRING;
	}
	if (i < argc && strcmp(argv[i], "--") == 0)
		i++;
	else if (i < argc && argv[i][0] == '-')
		return CLI_USAGE;
	if (i < argc) {
		c->script = argv[i];
		c->name = argv[i];
		rest(c, argc, argv, i + 1);
		return CLI_SCRIPT;
	}
	return stdin_tty ? CLI_TERMINAL : CLI_STDIN;
}

void cli_usage(FILE *f) {
	fprintf(f, "usage: hermit [script [argument...]]\n"
	           "       hermit -c command [name [argument...]]\n"
	           "       hermit --version\n");
}
