#ifndef HERMIT_EDIT_H
#define HERMIT_EDIT_H

#include <stddef.h>
#include <stdint.h>

#include "keys.h"
#include "strops.h"

enum edit_mode { EDIT_INSERT, EDIT_NORMAL, EDIT_VISUAL, EDIT_VLINE };

enum edit_action { EDIT_NONE, EDIT_ACCEPT, EDIT_CANCEL, EDIT_EOF, EDIT_HELP };

struct edit_env {
	int (*complete)(void *ctx, const char *s, size_t n);
	void *ctx;
	char *const *hist;
	size_t nhist;
};

struct edit_snap {
	char *text;
	size_t len, cur;
	struct edit_snap *next;
};

struct edit {
	struct obuf buf;
	size_t cur;
	enum edit_mode mode;
	size_t anchor;
	unsigned count, opcount;
	int op;
	int leader;
	int pend;
	int obj;
	int find;
	uint32_t find_ch;
	struct obuf reg;
	int reg_lines;
	struct edit_snap *undo, *redo;
	int nundo;
	int snapped;
	long hpos;
	struct obuf draft;
	long want_col;
	char help[256];
};

void edit_init(struct edit *e);
void edit_free(struct edit *e);
void edit_reset(struct edit *e);
void edit_set(struct edit *e, const char *s, size_t n);
int edit_key(struct edit *e, const struct key *k, const struct edit_env *env);
int edit_selection(const struct edit *e, size_t *a, size_t *b);

#endif
