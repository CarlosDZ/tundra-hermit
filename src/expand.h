#ifndef HERMIT_EXPAND_H
#define HERMIT_EXPAND_H

#include "arena.h"
#include "ast.h"
#include "vars.h"

struct frame {
	const char *name;
	char **args;
	size_t nargs;
};

typedef void (*dir_entry_fn)(void *arg, const char *name, int is_dir,
                             int is_link);

struct expand_ops {
	int (*sub)(void *ctx, struct node *n, char **out, size_t *len);
	int (*list_dir)(void *ctx, const char *dir, dir_entry_fn each, void *arg);
	int (*stat_path)(void *ctx, const char *path, int *is_dir);
	const char *(*home)(void *ctx, const char *user);
};

struct expand {
	struct vars *vars;
	struct frame *frame;
	int status, sub_status;
	long pid, last_bg;
	int strict;
	struct arena *arena;
	const struct expand_ops *ops;
	void *ctx;
	int line, col;
	char err[256];
};

int expand_word(struct expand *e, struct word *w, int glob,
                struct strlist *out);
int expand_words(struct expand *e, struct word *w, int glob,
                 struct strlist *out);
int expand_string(struct expand *e, struct word *w, char **out);
int expand_patterns(struct expand *e, struct word *w, struct strlist *out);
int pattern_match(const char *pat, const char *s);
int arith_eval(struct expand *e, const char *expr, long *out);
int arith_text(struct expand *e, const char *text, long *out);

#endif
