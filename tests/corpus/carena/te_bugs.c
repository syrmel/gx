/* te_bugs.c: a small host of tinyexpr with one arena per expression
 * (te_arena.h), correct with -DBUG=0, and with one lifetime slip with
 * -DBUG=1 to 4 (tests/corpus/LOG-carena.md; tests/corpus/carena.sh).
 * usage: te_bugs FILE   each line compiled and evaluated; for each its error
 * position, its value, and the difference from the last expression that
 * compiled. */
#include <stdint.h>
#include "te_arena.h"

#ifndef BUG
#define BUG 0
#endif

static double X = 2.0, Y = 3.0, Z = 5.0;

static unsigned long long bits(double v)
{
	uint64_t u;

	if (v != v)
		return 0x7ff8000000000000ull;
	memcpy(&u, &v, sizeof u);
	return u;
}

#if BUG == 3
/* the host's variable lives in the function that binds it */
static void bind_x(te_variable *v)
{
	double x = 2.0;

	v->name = "x";
	v->address = &x;
	v->type = TE_VARIABLE;
	v->context = 0;
}
#endif

/* the variable table: x, y and z, made when the first expression asks */
static const te_variable *table(void)
{
#if BUG == 2
	/* made in the arena that ends with this expression */
	static te_variable *tab;

	if (!tab) {
		tab = arena_alloc(&te_arena, 3 * sizeof *tab);
#else
	static te_variable tab[3];
	static int made;

	if (!made) {
		made = 1;
#endif
		memset(tab, 0, 3 * sizeof *tab);
#if BUG == 4
		/* the names split out of a working copy of their declaration */
		{
			char *work = arena_strdup(&te_arena, "x y z");

			work[1] = work[3] = 0;
			tab[0].name = work;
			tab[1].name = work + 2;
			tab[2].name = work + 4;
		}
#else
		tab[0].name = "x";
		tab[1].name = "y";
		tab[2].name = "z";
#endif
		tab[0].address = &X;
		tab[1].address = &Y;
		tab[2].address = &Z;
#if BUG == 3
		bind_x(&tab[0]);
#endif
	}
	return tab;
}

int main(int argc, char **argv)
{
	static char line[1 << 16];
	FILE *f;
#if BUG == 1
	te_expr *last = NULL; /* the tree of the last expression */
#else
	double last_value = 0.0;
	int have_last = 0;
#endif

	if (argc != 2 || !(f = fopen(argv[1], "r"))) {
		fprintf(stderr, "usage: te_bugs FILE\n");
		return 2;
	}
	while (fgets(line, sizeof line, f)) {
		const te_variable *vars;
		te_expr *root;
		int error;

		line[strcspn(line, "\n")] = 0;
		vars = table();
		root = te_compile(line, vars, 3, &error);
		printf("err %d\n", error);
		if (root) {
			double v = te_eval(root);

			printf("= %016llx\n", bits(v));
#if BUG == 1
			if (last)
				printf("d %016llx\n", bits(v - te_eval(last)));
			last = root;
#else
			if (have_last)
				printf("d %016llx\n", bits(v - last_value));
			last_value = v;
			have_last = 1;
#endif
		}
		arena_reset(&te_arena);
	}
	fclose(f);
	arena_free(&te_arena);
	return 0;
}
