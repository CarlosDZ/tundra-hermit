#ifndef HERMIT_EDIT_H
#define HERMIT_EDIT_H

#include <stddef.h>
#include <stdint.h>

#include "complete.h"
#include "keys.h"
#include "strops.h"

enum edit_mode { EDIT_INSERT, EDIT_NORMAL, EDIT_VISUAL, EDIT_VLINE };

enum edit_action {
	EDIT_NONE,
	EDIT_ACCEPT,
	EDIT_CANCEL,
	EDIT_EOF,
	EDIT_HELP,
	EDIT_SEARCH,
};

#define EDIT_MATCHES 50

struct edit_env {
	int (*complete)(void *ctx, const char *s, size_t n);
	void *ctx;
	char *const *hist;
	size_t nhist;
	char *const *all;
	size_t nall;
	size_t (*candidates)(void *ctx, const char *s, size_t cur,
	                     struct cands *out, size_t *start);
	void *cctx;
	const char *(*abbr)(void *ctx, const char *word);
	void *actx;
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
	size_t help_a, help_b;
	int ph;
	size_t ph_a, ph_b;
	int searching;
	struct obuf query;
	struct obuf saved;
	size_t saved_cur;
	enum edit_mode saved_mode;
	size_t sel;
	const char *matches[EDIT_MATCHES];
	size_t nmatch;
	int menu;
	struct cands cands;
	size_t msel;
	size_t wstart;
};

void edit_init(struct edit *e);
void edit_free(struct edit *e);
void edit_reset(struct edit *e);
void edit_set(struct edit *e, const char *s, size_t n);
void edit_replace(struct edit *e, size_t a, size_t b, const char *s, size_t n);
int edit_mark(const char *s, size_t n, size_t *a, size_t *b);
int edit_key(struct edit *e, const struct key *k, const struct edit_env *env);
int edit_selection(const struct edit *e, size_t *a, size_t *b);
void edit_search_update(struct edit *e, const struct edit_env *env);
const char *edit_hint(const struct edit *e, const struct edit_env *env);

#endif
