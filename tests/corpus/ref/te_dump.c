/* te_dump: a driver for the original tinyexpr (tests/corpus/SOURCES:
 * tinyexpr.c and .h, fetched by tests/corpus/fetch.sh), the oracle of
 * tests/corpus/tinyexpr.sh. It prints what tests/corpus/tinyexpr/dump.gx
 * prints for the port: each line of FILE compiled with the same variables and
 * functions, its error position, or its tree (after folding) and its value for
 * three settings of x, y and z. "bench N FILE" is the benchmark (make
 * compare): every expression compiled, evaluated for 20 values of x and
 * freed, N times over. Built with the flags of a configuration
 * (-DTE_POW_FROM_RIGHT, -DTE_NAT_LOG). The driver is this project's; it
 * includes tinyexpr.c to read the tree it builds. */
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
/* TE_RELEASE ends the tree of one expression (NULL if it didn't compile):
 * te_free, or with -DTE_ARENA the arena's reset (../carena/te_arena.h) */
#ifdef TE_ARENA
#include "../carena/te_arena.h"
#else
#include "tinyexpr.c"
#define TE_RELEASE(root) te_free(root)
#endif

static double X, Y, Z, Base = 100.0;

#define P2 a - b * 3.0
#define P3 a + 2.0 * b + 3.0 * c
#define P4 P3 + 4.0 * d
#define P5 P4 + 5.0 * e
#define P6 P5 + 6.0 * f
#define P7 P6 + 7.0 * g
#define A1 double a
#define A2 A1, double b
#define A3 A2, double c
#define A4 A3, double d
#define A5 A4, double e
#define A6 A5, double f
#define A7 A6, double g
static double f0(void) { return 7.0; }
static double f1(A1) { return a * 2.0; }
static double f2(A2) { return P2; }
static double f3(A3) { return P3; }
static double f4(A4) { return P4; }
static double f5(A5) { return P5; }
static double f6(A6) { return P6; }
static double f7(A7) { return P7; }
static double g0(void *x) { return *(double *)x; }
static double g1(void *x, A1) { return *(double *)x + f1(a); }
static double g2(void *x, A2) { return *(double *)x + f2(a, b); }
static double g3(void *x, A3) { return *(double *)x + f3(a, b, c); }
static double g4(void *x, A4) { return *(double *)x + f4(a, b, c, d); }
static double g5(void *x, A5) { return *(double *)x + f5(a, b, c, d, e); }
static double g6(void *x, A6) { return *(double *)x + f6(a, b, c, d, e, f); }
static double g7(void *x, A7) { return *(double *)x + f7(a, b, c, d, e, f, g); }

#define F(n) {"f" #n, f##n, TE_FUNCTION##n | TE_FLAG_PURE, 0}
#define G(n) {"g" #n, g##n, TE_CLOSURE##n, &Base}
#define H(n) {"h" #n, g##n, TE_CLOSURE##n | TE_FLAG_PURE, &Base}
static const te_variable vars[] = {
	{"x", &X, TE_VARIABLE, 0}, {"y", &Y, TE_VARIABLE, 0}, {"z", &Z, TE_VARIABLE, 0},
	F(0), F(1), F(2), F(3), F(4), F(5), F(6), F(7),
	G(0), G(1), G(2), G(3), G(4), G(5), G(6), G(7),
	H(0), H(1), H(2), H(3), H(4), H(5), H(6), H(7),
};
#define NVARS (int)(sizeof vars / sizeof *vars)

static unsigned long long bits(double v)
{
	uint64_t u;

	if (v != v)
		return 0x7ff8000000000000ull;
	memcpy(&u, &v, sizeof u);
	return u;
}

static void show(const te_expr *n, int depth)
{
	int i, arity;

	printf("%*s", depth, "");
	switch (TYPE_MASK(n->type)) {
	case TE_CONSTANT:
		printf("C %016llx\n", bits(n->value));
		break;
	case TE_VARIABLE:
		printf("V %s\n", n->bound == &X ? "x" : n->bound == &Y ? "y" : "z");
		break;
	default:
		arity = ARITY(n->type);
		printf("F%d%s\n", arity, IS_PURE(n->type) ? " pure" : "");
		for (i = 0; i < arity; i++)
			show(n->parameters[i], depth + 1);
	}
}

/* the file's lines, each a C string */
static char **lines(const char *path, int *count)
{
	FILE *f = fopen(path, "rb");
	char **all = NULL, *buf, *p, *end;
	long n;

	if (!f) {
		fprintf(stderr, "te_dump: cannot read %s\n", path);
		exit(2);
	}
	fseek(f, 0, SEEK_END);
	n = ftell(f);
	rewind(f);
	buf = malloc(n + 1);
	if (fread(buf, 1, n, f) != (size_t)n)
		exit(2);
	buf[n] = 0;
	fclose(f);
	*count = 0;
	for (p = buf; p < buf + n; p = end + 1) {
		end = memchr(p, '\n', buf + n - p);
		if (!end)
			end = buf + n;
		*end = 0;
		all = realloc(all, (*count + 1) * sizeof *all);
		all[(*count)++] = p;
	}
	return all;
}

static int bench(int times, const char *path)
{
	int count, i, k, error;
	char **all = lines(path, &count);
	long compiled = 0;
	unsigned long long sum = 0;

	X = 0.0; Y = 3.0; Z = 5.0;
	while (times-- > 0)
		for (i = 0; i < count; i++) {
			te_expr *root = te_compile(all[i], vars, NVARS, &error);

			if (root) {
				compiled++;
				for (k = 0; k < 20; k++) {
					X = k;
					sum += bits(te_eval(root));
				}
			}
			TE_RELEASE(root);
		}
	printf("compiled %ld sum %016llx\n", compiled, sum);
	return 0;
}

int main(int argc, char **argv)
{
	int count, i, error;
	char **all;

	if (argc == 4 && !strcmp(argv[1], "bench"))
		return bench(atoi(argv[2]), argv[3]);
	if (argc != 2) {
		fprintf(stderr, "usage: te_dump FILE | te_dump bench N FILE\n");
		return 2;
	}
	all = lines(argv[1], &count);
	for (i = 0; i < count; i++) {
		te_expr *root;

		X = 2.0; Y = 3.0; Z = 5.0;
		root = te_compile(all[i], vars, NVARS, &error);
		printf("err %d\n", error);
		if (root) {
			show(root, 0);
			printf("= %016llx\n", bits(te_eval(root)));
			X = -1.5; Y = 0.0; Z = 1e300;
			printf("= %016llx\n", bits(te_eval(root)));
			X = 170.0; Y = -0.0; Z = 0.5;
			printf("= %016llx\n", bits(te_eval(root)));
		}
		TE_RELEASE(root);
	}
	return 0;
}
