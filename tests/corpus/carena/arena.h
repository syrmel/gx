/* arena.h: one bump arena, as a careful C program would write it
 * (tests/corpus/LOG-carena.md). arena_alloc takes from malloc'd chunks,
 * arena_reset ends every object at once. How a reset ends them is chosen at
 * build time, since it decides what AddressSanitizer can see:
 *   (default)       the chunks are kept and reused, and poisoned: a read of
 *                   an ended object is reported until the memory is handed
 *                   out again
 *   -DARENA_FREE    the chunks are freed: ASan reports reads of them while
 *                   its quarantine holds them
 *   -DARENA_PLAIN   reused, nothing told to ASan: the common hand-written one
 * Out of memory exits: these are test programs. */
#ifndef ARENA_H
#define ARENA_H
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if !defined(ARENA_FREE) && !defined(ARENA_PLAIN)
#if defined(__SANITIZE_ADDRESS__)
#define ARENA_POISON 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
#define ARENA_POISON 1
#endif
#endif
#endif
#ifdef ARENA_POISON
#include <sanitizer/asan_interface.h>
#else
#define ASAN_POISON_MEMORY_REGION(p, n) ((void)(p), (void)(n))
#define ASAN_UNPOISON_MEMORY_REGION(p, n) ((void)(p), (void)(n))
#endif

enum { ARENA_CHUNK = 4096, ARENA_ALIGN = 16 };

struct chunk {
	struct chunk *next;
	size_t cap, used;
	_Alignas(16) unsigned char data[];
};

struct arena {
	struct chunk *first, *cur;
};

static inline void *arena_alloc(struct arena *a, size_t n)
{
	struct chunk *c = a->cur;
	size_t need = (n + ARENA_ALIGN - 1) & ~(size_t)(ARENA_ALIGN - 1);
	void *p;

	if (need < n)
		goto fail;
	while (c && c->cap - c->used < need && c->next) {
		c = c->next;
		a->cur = c;
	}
	if (!c || c->cap - c->used < need) {
		size_t cap = need > ARENA_CHUNK ? need : ARENA_CHUNK;
		struct chunk *k = malloc(sizeof *k + cap);

		if (!k)
			goto fail;
		k->next = NULL;
		k->cap = cap;
		k->used = 0;
		ASAN_POISON_MEMORY_REGION(k->data, cap);
		if (c)
			c->next = k;
		else
			a->first = k;
		a->cur = c = k;
	}
	p = c->data + c->used;
	c->used += need;
	ASAN_UNPOISON_MEMORY_REGION(p, n);
	return p;
fail:
	fputs("arena: out of memory\n", stderr);
	exit(70);
}

static inline char *arena_strdup(struct arena *a, const char *s)
{
	size_t n = strlen(s) + 1;

	return memcpy(arena_alloc(a, n), s, n);
}

static inline void arena_free(struct arena *a)
{
	struct chunk *c = a->first, *next;

	for (; c; c = next) {
		next = c->next;
		ASAN_UNPOISON_MEMORY_REGION(c->data, c->cap);
		free(c);
	}
	a->first = a->cur = NULL;
}

static inline void arena_reset(struct arena *a)
{
#ifdef ARENA_FREE
	arena_free(a);
#else
	struct chunk *c;

	for (c = a->first; c; c = c->next) {
		c->used = 0;
		ASAN_POISON_MEMORY_REGION(c->data, c->cap);
	}
	a->cur = a->first;
#endif
}
#endif
