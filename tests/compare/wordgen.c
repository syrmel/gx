/* wordgen N: N words of text on stdout, ten to a line, for wordfreq. The
 * vocabulary is 200,000 made-up lowercase words; which one comes next is
 * skewed (u^3) so a few are very common and most are rare. A fixed seed
 * and our own generator: the same text everywhere. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#define VOCAB 200000

static uint64_t seed = 0x9e3779b97f4a7c15u;

static uint64_t next(void) /* xorshift64* */
{
	seed ^= seed >> 12;
	seed ^= seed << 25;
	seed ^= seed >> 27;
	return seed * 2685821657736338717u;
}

static char words[VOCAB][16];

int main(int argc, char **argv)
{
	long n = argc > 1 ? atol(argv[1]) : 1000, i;
	int w, k;

	for (w = 0; w < VOCAB; w++) {
		int len = 2 + (int)(next() % 11);

		for (k = 0; k < len; k++)
			words[w][k] = (char)('a' + next() % 26);
		words[w][len] = 0;
	}
	for (i = 0; i < n; i++) {
		double u = (double)(next() >> 11) / 9007199254740992.0;

		fputs(words[(int)(u * u * u * VOCAB)], stdout);
		putchar(i % 10 == 9 ? '\n' : ' ');
	}
	if (n % 10)
		putchar('\n');
	return 0;
}
