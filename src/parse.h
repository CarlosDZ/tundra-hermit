#ifndef HERMIT_PARSE_H
#define HERMIT_PARSE_H

#include <stddef.h>

#include "arena.h"
#include "ast.h"

struct parse_error {
	int line, col;
	int incomplete;
	char msg[192];
};

struct word *parse_text(struct arena *a, const char *src, size_t len,
                        struct parse_error *err);
struct node *parse_program(struct arena *a, const char *src, size_t len,
                           struct parse_error *err);

#endif
