#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "arena.h"
#include "config.h"
#include "trust.h"

#define CONF_MAX (256 << 10)
#define SYS_CONF "/etc/tundra/hermit"

void conf_free(struct conf *c) {
	free(c->prompt);
	sl_free(&c->abbr_names);
	sl_free(&c->abbr_values);
	sl_free(&c->env_names);
	sl_free(&c->env_values);
	memset(c, 0, sizeof *c);
}

static void set_pair(struct strlist *names, struct strlist *values,
                     const char *name, const char *value) {
	for (size_t i = 0; i < names->n; i++) {
		if (strcmp(names->v[i], name) == 0) {
			free(values->v[i]);
			values->v[i] = xstrdup(value);
			return;
		}
	}
	sl_pushs(names, name);
	sl_pushs(values, value);
}

static void warn(struct strlist *w, int line, const char *fmt, const char *a) {
	char msg[200];
	char what[160];
	snprintf(what, sizeof what, fmt, a);
	snprintf(msg, sizeof msg, "%d: %s", line, what);
	sl_pushs(w, msg);
}

static int by_line(const void *a, const void *b) {
	return atoi(*(char *const *)a) - atoi(*(char *const *)b);
}

void conf_read(const struct tconf *g, struct conf *c, struct strlist *w) {
	size_t first = w->n;
	for (int b = 0; b < g->nblocks; b++) {
		const char *name = g->blocks[b].name;
		if (strcmp(name, "abbr") && strcmp(name, "env"))
			warn(w, g->blocks[b].line, "unknown block %s", name);
	}
	for (int i = 0; i < g->n; i++) {
		const struct tconf_item *it = &g->items[i];
		const char *block = it->block < 0 ? NULL : g->blocks[it->block].name;
		if (!block) {
			if (strcmp(it->key, "prompt") == 0) {
				free(c->prompt);
				c->prompt = xstrdup(it->value);
			} else {
				warn(w, it->line, "unknown key %s", it->key);
			}
		} else if (strcmp(block, "abbr") == 0) {
			set_pair(&c->abbr_names, &c->abbr_values, it->key, it->value);
		} else if (strcmp(block, "env") == 0) {
			if (var_valid_name(it->key))
				set_pair(&c->env_names, &c->env_values, it->key, it->value);
			else
				warn(w, it->line, "bad variable name %s", it->key);
		}
	}
	if (w->n > first)
		qsort(w->v + first, w->n - first, sizeof *w->v, by_line);
}

void conf_load_file(const char *path, struct conf *c) {
	struct stat st;
	if (stat(path, &st) < 0)
		return;
	if (!trusted_file(path, &st)) {
		fprintf(stderr, "hermit: %s: ignored, others can write it\n", path);
		return;
	}
	struct obuf b = {0};
	static struct tconf g;
	if (trusted_read(path, CONF_MAX, &b) < 0) {
		fprintf(stderr, "hermit: %s: cannot be read\n", path);
	} else if (tconf_parse(b.s ? b.s : "", b.n, &g) < 0) {
		fprintf(stderr, "hermit: %s:%d: %s\n", path, g.err_line, g.err);
	} else {
		struct strlist w = {0};
		conf_read(&g, c, &w);
		for (size_t i = 0; i < w.n; i++)
			fprintf(stderr, "hermit: %s:%s\n", path, w.v[i]);
		sl_free(&w);
	}
	ob_free(&b);
}
