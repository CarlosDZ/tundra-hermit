#ifndef HERMIT_PROMPT_H
#define HERMIT_PROMPT_H

#include "strops.h"

#define PROMPT_DEFAULT "[{user}@{host}] {dir} ({git}) {mark >>} "

struct prompt_in {
	const char *dir;
	const char *git;
	int status;
	int (*fn)(void *ctx, const char *name, struct obuf *out);
	void *ctx;
	const char *user;
	const char *host;
	int root;
};

void prompt_expand(const char *tmpl, const struct prompt_in *in,
                   struct obuf *out);
void prompt_dir(const char *pwd, const char *home, struct obuf *out);
int git_branch(const char *dir, struct obuf *out);

#endif
