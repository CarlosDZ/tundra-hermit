#ifndef HERMIT_COMPLETE_H
#define HERMIT_COMPLETE_H

#include <stddef.h>
#include <tundra/conf.h>
#include <tundra/tome.h>

#include "strops.h"

struct cand {
	char *text;
	char *desc;
	int dir;
	int raw;
};

struct cands {
	struct cand *v;
	size_t n, cap;
};

void cands_add(struct cands *c, const char *text, size_t n, const char *desc,
               int dir);
void cands_free(struct cands *c);
void cands_clear(struct cands *c);

enum { FILES_ALL, FILES_DIRS, FILES_EXEC };

struct comp_env {
	void *ctx;
	void (*commands)(void *ctx, const char *prefix, struct cands *out);
	void (*variables)(void *ctx, const char *prefix, struct cands *out);
	void (*files)(void *ctx, const char *dir, const char *prefix, int which,
	              struct cands *out);
	int (*spec)(void *ctx, const char *cmd, struct tconf *g);
	int (*run)(void *ctx, const char *cmd, struct obuf *out);
	const struct ttome *(*tome)(void *ctx, const char *name);
	const struct ttome *(*man)(void *ctx, const char *name);
	void (*subs)(void *ctx, const char *cmd, const char *prefix,
	             struct cands *out);
	void (*names)(void *ctx, const char *type, const char *prefix,
	              struct cands *out);
};

size_t complete(const char *buf, size_t cur, const struct comp_env *env,
                struct cands *out, size_t *start);
void comp_escape(const char *s, struct obuf *out);
size_t comp_common(const struct cands *c);
void comp_word(const char *buf, size_t start, size_t cur, struct obuf *out);
int comp_command_word(const char *buf, size_t cur, size_t *start);

#endif
