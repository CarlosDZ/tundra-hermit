#ifndef HERMIT_HIGHLIGHT_H
#define HERMIT_HIGHLIGHT_H

#include <stddef.h>

enum style {
	ST_PLAIN,
	ST_CMD,
	ST_KEYWORD,
	ST_STRING,
	ST_VAR,
	ST_OP,
	ST_COMMENT,
	ST_ERROR,
};

struct hl_env {
	int (*command)(void *ctx, const char *name);
	int (*glob)(void *ctx, const char *word);
	void *ctx;
};

void highlight(const char *s, size_t n, const struct hl_env *env,
               unsigned char *st);

#endif
