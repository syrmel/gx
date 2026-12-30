#ifndef ARENA_H
#define ARENA_H
#include <stddef.h>

/* Widest alignment the arena guarantees. Own union rather than
 * max_align_t, which tcc's <stddef.h> lacks; offsetof works everywhere. */
union arena_max {
	long long ll;
	long double ld;
	double d;
	void *p;
	void (*fp)(void);
};
struct arena_align_probe { char c; union arena_max u; };
#define ARENA_ALIGN offsetof(struct arena_align_probe, u)

struct arena_chunk;

struct arena {
	struct arena_chunk *head;
	char *p;     /* next free byte in head chunk */
	size_t left; /* bytes left in head chunk */
};

void arena_init(struct arena *a);
void *arena_alloc(struct arena *a, size_t n); /* zeroed, ARENA_ALIGN-aligned; dies on OOM */
char *arena_strndup(struct arena *a, const char *s, size_t n);
void arena_free(struct arena *a);

#define ARENA_NEW(a, T) ((T *)arena_alloc((a), sizeof(T)))

#endif
