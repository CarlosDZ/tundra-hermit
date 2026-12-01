#ifndef HERMIT_CONFIG_H
#define HERMIT_CONFIG_H

#include <tundra/conf.h>

#include "vars.h"

struct conf {
	char *prompt;
	struct strlist abbr_names, abbr_values;
	struct strlist env_names, env_values;
};

void conf_free(struct conf *c);
void conf_read(const struct tconf *g, struct conf *c, struct strlist *warn);
void conf_load_file(const char *path, struct conf *c);

#endif
