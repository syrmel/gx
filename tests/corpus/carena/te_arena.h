/* te_arena.h: tinyexpr with its nodes in one arena (tests/corpus/LOG-carena.md).
 * The original, unchanged, with malloc and free renamed around it: a node comes
 * from the arena, te_free gives nothing back, and TE_RELEASE ends the tree by
 * resetting. A C program that owned the source would delete te_free's walk;
 * here it stays, unused by the driver. Needs -I of the original. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "arena.h"

static struct arena te_arena;

#define malloc(n) arena_alloc(&te_arena, (n))
#define free(p) ((void)(p))
#include "tinyexpr.c"
#undef malloc
#undef free

#define TE_RELEASE(root) ((void)(root), arena_reset(&te_arena))
