#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "arena.h"
#include "util.h"

#define CHUNK_SIZE ((size_t)64 * 1024)

_Static_assert((ARENA_ALIGN & (ARENA_ALIGN - 1)) == 0, "ARENA_ALIGN must be a power of two");

struct arena_chunk {
	struct arena_chunk *next;
	union arena_max data[]; /* payload starts ARENA_ALIGN-aligned */
};

void arena_init(struct arena *a)
{
	a->head = NULL;
	a->p = NULL;
	a->left = 0;
}

void *arena_alloc(struct arena *a, size_t n)
{
	char *p;

	if (n > SIZE_MAX - ARENA_ALIGN)
		die("arena: allocation too large");
	n = (n + ARENA_ALIGN - 1) & ~(size_t)(ARENA_ALIGN - 1);
	if (n == 0)
		n = ARENA_ALIGN;
	if (a->left < n) {
		size_t cap = n > CHUNK_SIZE ? n : CHUNK_SIZE;
		struct arena_chunk *c;

		if (cap > SIZE_MAX - sizeof *c)
			die("arena: allocation too large");
		c = malloc(sizeof *c + cap);
		if (!c)
			die("arena: out of memory (%lu bytes)", (unsigned long)cap);
		c->next = a->head;
		a->head = c;
		a->p = (char *)c->data;
		a->left = cap;
	}
	p = a->p;
	a->p += n;
	a->left -= n;
	/* All-bits-zero is NULL / 0 / 0.0 on every platform we target. */
	memset(p, 0, n);
	return p;
}

char *arena_strndup(struct arena *a, const char *s, size_t n)
{
	char *d = arena_alloc(a, n + 1);

	memcpy(d, s, n);
	d[n] = '\0';
	return d;
}

void arena_free(struct arena *a)
{
	struct arena_chunk *c = a->head, *next;

	for (; c; c = next) {
		next = c->next;
		free(c);
	}
	arena_init(a);
}
