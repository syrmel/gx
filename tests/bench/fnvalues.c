/* fnvalues: the comparator of a merge sort of 5M ints, passed as gxc would
 * pass it: a one-word function pointer (today), a two-word function value
 * (plain, through its thunk, or bound), an interface value (pointer and
 * vtable), and inlined (a monomorphized generic). The numbers are
 * in the project's notes. cc -O2 -o fnvalues tests/bench/fnvalues.c && ./fnvalues */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

typedef int (*fn1)(int64_t, int64_t);                       /* today: one word */
typedef struct { int (*code)(void *, int64_t, int64_t); void *ctx; } fn2; /* A: two words */
struct opts { int desc; };

static int less(int64_t a, int64_t b) { return a < b; }
static int thunk_less(void *ctx, int64_t a, int64_t b) { (void)ctx; return less(a, b); }
static int by_opts(struct opts *o, int64_t a, int64_t b) { return o->desc ? a > b : a < b; }
static int thunk_by_opts(void *ctx, int64_t a, int64_t b) { return by_opts(ctx, a, b); }
/* an interface value: (ptr, vtable) */
struct ord_vt { int (*less)(void *, int64_t, int64_t); };
typedef struct { void *p; const struct ord_vt *vt; } ord;
static const struct ord_vt opts_vt = { thunk_by_opts };

#define SORT(NAME, T, CALL) \
	static void NAME(int64_t *a, int64_t *b, size_t lo, size_t hi, T f) \
	{ \
		size_t mid, i, j, k; \
		if (hi - lo < 2) \
			return; \
		mid = lo + (hi - lo) / 2; \
		NAME(a, b, lo, mid, f); \
		NAME(a, b, mid, hi, f); \
		i = lo, j = mid, k = lo; \
		while (i < mid && j < hi) \
			b[k++] = CALL(a[j], a[i]) ? a[j++] : a[i++]; \
		while (i < mid) \
			b[k++] = a[i++]; \
		while (j < hi) \
			b[k++] = a[j++]; \
		memcpy(a + lo, b + lo, (hi - lo) * sizeof *a); \
	}
SORT(sort1, fn1, f)
#define C2(x, y) f.code(f.ctx, x, y)
SORT(sort2, fn2, C2)
#define CI(x, y) f.vt->less(f.p, x, y)
SORT(sorti, ord, CI)
#define CS(x, y) ((x) < (y))
SORT(sorts, int, CS) /* monomorphized: the comparison inlined */

static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec / 1e9; }

int main(int argc, char **argv)
{
	size_t n = 5000000; int64_t *src = malloc(n * 8), *a = malloc(n * 8), *b = malloc(n * 8);
	struct opts o = { 0 };
	srand(argc > 9 ? atoi(argv[1]) : 1);
	for (size_t i = 0; i < n; i++) src[i] = rand();
	/* the function values come from memory the compiler can't see through, as in a library */
	fn1 volatile v1 = less; fn2 volatile v2 = { thunk_less, NULL }; fn2 volatile vb = { thunk_by_opts, &o };
	ord volatile vi = { &o, &opts_vt };
	for (int r = 0; r < 3; r++) {
		double t;
		memcpy(a, src, n * 8); t = now(); sort1(a, b, 0, n, v1); printf("one word, plain fn       %.3f s\n", now() - t);
		memcpy(a, src, n * 8); t = now(); sort2(a, b, 0, n, (fn2){v2.code, v2.ctx}); printf("two words, plain (thunk) %.3f s\n", now() - t);
		memcpy(a, src, n * 8); t = now(); sort2(a, b, 0, n, (fn2){vb.code, vb.ctx}); printf("two words, bound         %.3f s\n", now() - t);
		memcpy(a, src, n * 8); t = now(); sorti(a, b, 0, n, (ord){vi.p, vi.vt}); printf("interface (vtable)       %.3f s\n", now() - t);
		memcpy(a, src, n * 8); t = now(); sorts(a, b, 0, n, 0); printf("generic, inlined         %.3f s\n", now() - t);
		puts("");
	}
	return 0;
}
