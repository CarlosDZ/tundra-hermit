#ifndef HERMIT_STROPS_H
#define HERMIT_STROPS_H

#include <stddef.h>

#include "vars.h"

struct obuf {
	char *s;
	size_t n, cap;
};

void ob_add(struct obuf *b, char c);
void ob_addn(struct obuf *b, const char *s, size_t n);
void ob_adds(struct obuf *b, const char *s);
void ob_free(struct obuf *b);

int str_unescape(struct obuf *b, const char *s);
char *str_path_clean(const char *path);

typedef int (*line_reader)(void *ctx, struct strlist *out);

int str_string(int argc, char **argv, line_reader rd, void *ctx,
               struct strlist *out, char *err, size_t errn);

#endif
