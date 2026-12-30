/* te_rare.c: the tinyexpr host of te_bugs.c with its slips behind a guard
 * (tests/corpus/LOG-rarepath.md; tests/corpus/rarepath.sh). -DTIER=0 to 4 is
 * the guard (5: any of 1 to 4), -DBUG=1 or 3 the slip (0: the correct host, both guarded places
 * as they should be). usage: te_rare FILE, or with -DFUZZ a libFuzzer
 * target that takes the file's bytes. */
#include <math.h>
#include <stdint.h>
#include "te_arena.h"

#ifndef BUG
#define BUG 0
#endif
#ifndef TIER
#define TIER 0
#endif

static double X = 2.0, Y = 3.0, Z = 5.0;
static te_variable tab[3];
static FILE *out;

#if BUG == 3
/* the host's variable lives in the function that binds it */
static __attribute__((noinline)) void bind_x(te_variable *v)
{
	double x = 2.0;

	v->name = "x";
	v->address = &x;
	v->type = TE_VARIABLE;
	v->context = 0;
}
#else
static void bind_x(te_variable *v)
{
	v->name = "x";
	v->address = &X;
	v->type = TE_VARIABLE;
	v->context = 0;
}
#endif

/* a whole result above 2^53 */
#define BIG(root, v) ((root) && isfinite(v) && (v) == floor(v) && fabs(v) > 9007199254740992.0)

static int guard(const char *line, const te_expr *root, double v)
{
	(void)line, (void)root, (void)v;
#if TIER == 0
	return 1;
#elif TIER == 1
	return !root;
#elif TIER == 2
	return strlen(line) > 120;
#elif TIER == 3
	return !strcmp(line, "reset");
#elif TIER == 4
	return BIG(root, v);
#else /* any of the four: the correct host under the fuzzer */
	return !root || strlen(line) > 120 || !strcmp(line, "reset") || BIG(root, v);
#endif
}

static void host(FILE *f)
{
	static char line[1 << 16];
	te_expr *last = NULL; /* the tree of the last expression (te1) */
	double last_value = 0.0;
	int have_last = 0;

	memset(tab, 0, sizeof tab);
	tab[0].name = "x";
	tab[1].name = "y";
	tab[2].name = "z";
	tab[0].address = &X;
	tab[1].address = &Y;
	tab[2].address = &Z;
	while (fgets(line, sizeof line, f)) {
		te_expr *root;
		double v = 0.0;
		int error;

		line[strcspn(line, "\n")] = 0;
		root = te_compile(line, tab, 3, &error);
		fprintf(out, "err %d\n", error);
		if (root) {
			v = te_eval(root);
			fprintf(out, "= %.17g\n", v);
		}
		if (guard(line, root, v)) {
			fputs("rare\n", out);
#if BUG == 1
			if (last)
				fprintf(out, "last %.17g\n", te_eval(last));
#else
			if (have_last)
				fprintf(out, "last %.17g\n", last_value);
#endif
#if BUG != 1
			/* x back to its default */
			bind_x(&tab[0]);
#endif
		}
		if (root) {
#if BUG == 1
			last = root;
#endif
			last_value = v;
			have_last = 1;
		}
		arena_reset(&te_arena);
	}
	(void)last;
	arena_free(&te_arena);
}

#ifdef FUZZ
int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
	FILE *f;

	if (!size)
		return 0;
	if (!out && !(out = fopen("/dev/null", "w")))
		abort();
	if (!(f = fmemopen((void *)data, size, "r")))
		abort();
	host(f);
	fclose(f);
	return 0;
}
#else
int main(int argc, char **argv)
{
	FILE *f;

	if (argc != 2 || !(f = fopen(argv[1], "r"))) {
		fprintf(stderr, "usage: te_rare FILE\n");
		return 2;
	}
	out = stdout;
	host(f);
	fclose(f);
	return 0;
}
#endif
