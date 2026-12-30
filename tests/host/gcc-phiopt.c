/* gcc-phiopt.c: GCC 14.2 miscompiles this at -O1 and -O2 (ssa-phiopt).
 * Expected output: "-1" (no element of xs is falsy). With the bug: "10".
 *   gcc -std=c11 -O1 gcc-phiopt.c && ./a.out
 * truthy() reads the bool member only when the tag says B; gcc loads the
 * union's first byte before the tag test and computes (tag != B) | byte,
 * so for the I element holding 10 it yields a _Bool with value 11. */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

enum { TAG_B, TAG_I };
struct V { uint32_t tag; union { bool b; int64_t n; } u; };

__attribute__((noinline)) static int show(struct V v)
{
	return v.tag == TAG_I ? (int)v.u.n : -2;
}

static inline bool truthy(struct V v)
{
	bool r = 0;
	switch (v.tag) {
	case TAG_B: { bool b = v.u.b; r = b; break; }
	default: r = true; break;
	}
	return r;
}

__attribute__((noinline)) static struct V first(const struct V *xs, size_t n, bool want)
{
	for (size_t i = 0; i < n; i++) {
		struct V v = xs[i];
		int s = show(v);
		if (truthy(v) != want) {
			printf("stop at %d\n", s);
			return v;
		}
	}
	return (struct V){ .tag = TAG_I, .u = { .n = -1 } };
}

int main(void)
{
	struct V xs[] = { { TAG_I, { .n = 10 } }, { TAG_I, { .n = 20 } }, { TAG_I, { .n = 30 } } };
	struct V r = first(xs, 3, true);
	printf("%d\n", r.tag == TAG_I ? (int)r.u.n : -2);
	return 0;
}
