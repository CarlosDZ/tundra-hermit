#ifndef HERMIT_ARENA_H
#define HERMIT_ARENA_H

#include <stddef.h>

struct arena_chunk;

struct arena {
	struct arena_chunk *head;
};

_Noreturn void arena_oom(void);
void arena_init(struct arena *a);
void *arena_alloc(struct arena *a, size_t n);
void *xmalloc(size_t n) __attribute__((returns_nonnull));
void *xrealloc(void *p, size_t n) __attribute__((returns_nonnull));
char *xstrdup(const char *s);
char *arena_strndup(struct arena *a, const char *s, size_t n);
void arena_free(struct arena *a);

#endif
