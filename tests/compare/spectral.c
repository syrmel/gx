/* From the Benchmarks Game. Copyright © 2004-2008 Brent Fulgham,
 * 2005-2024 Isaac Gouy. Revised BSD licence: see THIRD-PARTY. */
/* spectral N: the spectral-norm benchmark, one thread. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

static double a(int i, int j)
{
	return 1.0 / ((i + j) * (i + j + 1) / 2 + i + 1);
}

static void times(const double *v, double *out, int n, int transpose)
{
	int i, j;

	for (i = 0; i < n; i++) {
		double s = 0;

		for (j = 0; j < n; j++)
			s += (transpose ? a(j, i) : a(i, j)) * v[j];
		out[i] = s;
	}
}

static void times_ata(const double *v, double *out, double *tmp, int n)
{
	times(v, tmp, n, 0);
	times(tmp, out, n, 1);
}

int main(int argc, char **argv)
{
	int n = argc > 1 ? atoi(argv[1]) : 100, i;
	double *u = malloc(n * sizeof *u), *v = malloc(n * sizeof *v), *tmp = malloc(n * sizeof *tmp);
	double vbv = 0, vv = 0;

	if (!u || !v || !tmp)
		return 1;
	for (i = 0; i < n; i++)
		u[i] = 1;
	for (i = 0; i < 10; i++) {
		times_ata(u, v, tmp, n);
		times_ata(v, u, tmp, n);
	}
	for (i = 0; i < n; i++) {
		vbv += u[i] * v[i];
		vv += v[i] * v[i];
	}
	printf("%.9f\n", sqrt(vbv / vv));
	return 0;
}
