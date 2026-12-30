/* From the Benchmarks Game. Copyright © 2004-2008 Brent Fulgham,
 * 2005-2024 Isaac Gouy. Revised BSD licence: see THIRD-PARTY. */
/* fannkuch N: the fannkuch-redux benchmark, one thread. */
#include <stdio.h>
#include <stdlib.h>

int main(int argc, char **argv)
{
	int n = argc > 1 ? atoi(argv[1]) : 7;
	int perm[32], perm1[32], count[32];
	int r = n, max_flips = 0, checksum = 0, perm_count = 0, i;

	if (n < 1 || n > 32)
		return 2;
	for (i = 0; i < n; i++)
		perm1[i] = i;
	for (;;) {
		int flips = 0, k;

		for (; r != 1; r--)
			count[r - 1] = r;
		for (i = 0; i < n; i++)
			perm[i] = perm1[i];
		while ((k = perm[0]) != 0) {
			int j;

			for (i = 0, j = k; i < j; i++, j--) {
				int t = perm[i];

				perm[i] = perm[j];
				perm[j] = t;
			}
			flips++;
		}
		if (flips > max_flips)
			max_flips = flips;
		checksum += perm_count % 2 == 0 ? flips : -flips;
		for (;;) {
			int perm0;

			if (r == n) {
				printf("%d\nPfannkuchen(%d) = %d\n", checksum, n, max_flips);
				return 0;
			}
			perm0 = perm1[0];
			for (i = 0; i < r; i++)
				perm1[i] = perm1[i + 1];
			perm1[r] = perm0;
			if (--count[r] > 0)
				break;
			r++;
		}
		perm_count++;
	}
}
