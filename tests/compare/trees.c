/* From the Benchmarks Game. Copyright © 2004-2008 Brent Fulgham,
 * 2005-2024 Isaac Gouy. Revised BSD licence: see THIRD-PARTY. */
/* trees N: the binary-trees benchmark, one thread. The same lifetimes as
 * G's pools: each tree's nodes come from a region (bump allocation in
 * 64 KB chunks), and a tree is dropped in one step. Clearing a region keeps
 * its chunks for the next tree, as apr_pool_clear does (the benchmarks
 * game's C programs use APR pools), so the short-lived trees reuse memory
 * instead of calling malloc again. */
#include <stdio.h>
#include <stdlib.h>

struct node {
	struct node *left, *right;
};

#define CHUNK_NODES (65536 / sizeof(struct node))

struct chunk {
	struct chunk *next;
	struct node nodes[CHUNK_NODES];
};

struct region {
	struct chunk *first, *cur; /* cur: the chunk being filled */
	size_t used;               /* nodes taken from cur */
};

static struct node *alloc(struct region *r)
{
	if (!r->cur || r->used == CHUNK_NODES) {
		struct chunk *c = r->cur ? r->cur->next : r->first;

		if (!c) { /* past the chunks kept: a new one */
			if (!(c = malloc(sizeof *c))) {
				perror("malloc");
				exit(1);
			}
			c->next = NULL;
			if (r->cur)
				r->cur->next = c;
			else
				r->first = c;
		}
		r->cur = c;
		r->used = 0;
	}
	return &r->cur->nodes[r->used++];
}

/* every node gone in one step; the chunks stay for the next tree */
static void clear(struct region *r)
{
	r->cur = NULL;
	r->used = 0;
}

static void release(struct region *r)
{
	struct chunk *c = r->first, *next;

	for (; c; c = next) {
		next = c->next;
		free(c);
	}
	r->first = r->cur = NULL;
	r->used = 0;
}

static struct node *make(struct region *r, int d)
{
	struct node *n = alloc(r);

	n->left = d > 0 ? make(r, d - 1) : NULL;
	n->right = d > 0 ? make(r, d - 1) : NULL;
	return n;
}

static long check(const struct node *n)
{
	return n->left ? 1 + check(n->left) + check(n->right) : 1;
}

int main(int argc, char **argv)
{
	int max = argc > 1 ? atoi(argv[1]) : 18, d;
	struct region stretch = { 0 }, long_lived = { 0 }, tmp = { 0 };
	struct node *ll;

	if (max < 6)
		max = 6;
	printf("stretch tree of depth %d\t check: %ld\n", max + 1, check(make(&stretch, max + 1)));
	release(&stretch);
	ll = make(&long_lived, max);
	for (d = 4; d <= max; d += 2) {
		long iters = 1L << (max - d + 4), sum = 0, i;

		for (i = 0; i < iters; i++) {
			sum += check(make(&tmp, d));
			clear(&tmp);
		}
		printf("%ld\t trees of depth %d\t check: %ld\n", iters, d, sum);
	}
	printf("long lived tree of depth %d\t check: %ld\n", max, check(ll));
	release(&tmp);
	release(&long_lived);
	return 0;
}
