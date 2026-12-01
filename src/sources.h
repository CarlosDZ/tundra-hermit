#ifndef HERMIT_SOURCES_H
#define HERMIT_SOURCES_H

#include <sys/stat.h>

#include "complete.h"
#include "strops.h"
#include "vars.h"

struct shell;

#define MAN_CACHE 8

struct sources {
	struct shell *shell;
	struct strlist path_cmds;
	char *path_key;
	struct timespec path_mtime_sum;
	char *man_name[MAN_CACHE];
	struct obuf man_text[MAN_CACHE];
	int man_next;
};

void sources_init(struct sources *src, struct shell *s);
void sources_free(struct sources *src);
void sources_env(struct sources *src, struct comp_env *env);
int trusted_file(const char *path, struct stat *st);

#endif
