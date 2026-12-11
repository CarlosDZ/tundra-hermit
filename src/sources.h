#ifndef HERMIT_SOURCES_H
#define HERMIT_SOURCES_H

#include <sys/stat.h>

#include "complete.h"
#include "strops.h"
#include "vars.h"

struct shell;

#define TOME_CACHE 8

struct tome_slot {
	char *name;
	int man;
	struct ttome *t;
	char *path;
	struct timespec mtime;
	struct timespec dirs[2];
};

struct sources {
	struct shell *shell;
	struct strlist path_cmds;
	char *path_key;
	struct timespec path_mtime_sum;
	struct tome_slot tomes[TOME_CACHE];
	int tome_next;
};

void sources_init(struct sources *src, struct shell *s);
void sources_free(struct sources *src);
void sources_env(struct sources *src, struct comp_env *env);

#endif
