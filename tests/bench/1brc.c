/* 1brc.c: the C reference for make bench. One thread, the file mapped,
 * an open-addressing table keyed by FNV-1a, temperatures in tenths as
 * integers: what examples/g1brc.gx does with -j 1, written plainly in C.
 * The output is byte-identical to g1brc's (the bench checks it).
 *   1brc FILE */
#define _POSIX_C_SOURCE 200809L
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#define SLOTS 16384 /* a power of two, well above the 413 stations */

struct stat_ {
	const char *name;
	size_t len;
	int min, max;
	int64_t sum, n;
};

static struct stat_ table[SLOTS];
static struct stat_ *used[SLOTS];
static size_t nused;

static struct stat_ *find(const char *name, size_t len)
{
	uint64_t h = 1469598103934665603u;
	size_t i;

	for (i = 0; i < len; i++)
		h = (h ^ (unsigned char)name[i]) * 1099511628211u;
	for (i = h & (SLOTS - 1);; i = (i + 1) & (SLOTS - 1)) {
		struct stat_ *s = &table[i];

		if (!s->name) {
			s->name = name;
			s->len = len;
			s->min = 1 << 30;
			s->max = -(1 << 30);
			used[nused++] = s;
			return s;
		}
		if (s->len == len && memcmp(s->name, name, len) == 0)
			return s;
	}
}

/* bytewise, shorter first on a tie: G's string order */
static int by_name(const void *a, const void *b)
{
	const struct stat_ *x = *(struct stat_ *const *)a, *y = *(struct stat_ *const *)b;
	int c = memcmp(x->name, y->name, x->len < y->len ? x->len : y->len);

	return c ? c : (x->len > y->len) - (x->len < y->len);
}

static void tenths(int64_t t)
{
	int64_t a = t < 0 ? -t : t;

	printf("%s%lld.%lld", t < 0 ? "-" : "", (long long)(a / 10), (long long)(a % 10));
}

/* floor(sum / n + 0.5): the mean in tenths, rounded half up */
static int64_t mean(int64_t sum, int64_t n)
{
	int64_t num = 2 * sum + n, den = 2 * n, q = num / den;

	return num % den != 0 && num < 0 ? q - 1 : q;
}

int main(int argc, char **argv)
{
	struct stat st;
	const char *p, *end;
	size_t i;
	int fd;

	if (argc != 2) {
		fprintf(stderr, "usage: 1brc FILE\n");
		return 2;
	}
	fd = open(argv[1], O_RDONLY);
	if (fd < 0 || fstat(fd, &st) != 0) {
		perror(argv[1]);
		return 1;
	}
	p = st.st_size ? mmap(NULL, (size_t)st.st_size, PROT_READ, MAP_PRIVATE, fd, 0) : "";
	if (p == MAP_FAILED) {
		perror("mmap");
		return 1;
	}
	end = p + st.st_size;
	while (p < end) {
		const char *semi = memchr(p, ';', (size_t)(end - p));
		struct stat_ *s;
		int t = 0, neg;

		if (!semi)
			break;
		s = find(p, (size_t)(semi - p));
		p = semi + 1;
		neg = p < end && *p == '-';
		p += neg;
		for (; p < end && *p != '\n'; p++)
			if (*p != '.')
				t = t * 10 + (*p - '0');
		p++;
		if (neg)
			t = -t;
		if (t < s->min)
			s->min = t;
		if (t > s->max)
			s->max = t;
		s->sum += t;
		s->n++;
	}
	qsort(used, nused, sizeof used[0], by_name);
	putchar('{');
	for (i = 0; i < nused; i++) {
		const struct stat_ *s = used[i];

		printf("%s%.*s=", i ? ", " : "", (int)s->len, s->name);
		tenths(s->min);
		putchar('/');
		tenths(mean(s->sum, s->n));
		putchar('/');
		tenths(s->max);
	}
	printf("}\n");
	return 0;
}
