#ifndef HERMIT_HISTORY_H
#define HERMIT_HISTORY_H

#include <stddef.h>
#include <sys/types.h>

#include "strops.h"
#include "vars.h"

struct hist_lists {
	char *const *session;
	size_t nsession;
	char *const *all;
	size_t nall;
};

void hist_escape(const char *s, size_t n, struct obuf *out);
void hist_unescape(const char *s, size_t n, struct obuf *out);
int hist_match(const char *entry, const char *query);
size_t hist_search(const struct hist_lists *l, const char *query,
                   const char **out, size_t max);
const char *hist_hint(const struct hist_lists *l, const char *text, size_t n);
int hist_bang(const struct hist_lists *l, const char *word, size_t n,
              struct obuf *out);

struct history {
	char *path;
	struct strlist all;
	off_t off;
	dev_t dev;
	ino_t ino;
	size_t trim_bytes;
	size_t keep;
};

void history_init(struct history *h, const char *home);
void history_free(struct history *h);
int history_load(struct history *h);
int history_add(struct history *h, const char *cmd, size_t n);

#endif
