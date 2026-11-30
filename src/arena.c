#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "arena.h"

#define ARENA_FIRST 1024
#define ARENA_CHUNK 65536

struct arena_chunk {
	struct arena_chunk *next;
	size_t used, size;
	max_align_t data[];
};

_Noreturn void arena_oom(void) {
	static const char msg[] = "hermit: out of memory\n";
	ssize_t r = write(STDERR_FILENO, msg, sizeof msg - 1);
	(void)r;
	_exit(1);
}

void arena_init(struct arena *a) { a->head = NULL; }

void *arena_alloc(struct arena *a, size_t n) {
	size_t align = sizeof(max_align_t);
	n = (n + align - 1) / align * align;
	if (n == 0)
		n = align;
	struct arena_chunk *c = a->head;
	if (!c || c->size - c->used < n) {
		size_t size = c ? c->size * 2 : ARENA_FIRST;
		if (size > ARENA_CHUNK)
			size = ARENA_CHUNK;
		if (size < n)
			size = n;
		c = malloc(sizeof *c + size);
		if (!c)
			arena_oom();
		c->size = size;
		c->used = 0;
		c->next = a->head;
		a->head = c;
	}
	void *p = (char *)c->data + c->used;
	c->used += n;
	memset(p, 0, n);
	return p;
}

void *xmalloc(size_t n) {
	void *p = malloc(n ? n : 1);
	if (!p)
		arena_oom();
	return p;
}

void *xrealloc(void *p, size_t n) {
	p = realloc(p, n ? n : 1);
	if (!p)
		arena_oom();
	return p;
}

char *xstrdup(const char *s) {
	size_t n = strlen(s);
	char *d = xmalloc(n + 1);
	memcpy(d, s, n + 1);
	return d;
}

char *arena_strndup(struct arena *a, const char *s, size_t n) {
	char *d = arena_alloc(a, n + 1);
	memcpy(d, s, n);
	d[n] = '\0';
	return d;
}

void arena_free(struct arena *a) {
	while (a->head) {
		struct arena_chunk *next = a->head->next;
		free(a->head);
		a->head = next;
	}
}
