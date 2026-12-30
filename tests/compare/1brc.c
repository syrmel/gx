/* 1brc [-j WORKERS] FILE: tests/bench/1brc.c on threads, for make compare.
 * The file is mapped; each of WORKERS pthreads (default 1) scans the lines
 * that start in its share into a table of its own (open addressing, FNV-1a,
 * tenths as integers); the main thread merges the tables. The output is
 * byte-identical to examples/g1brct.gx's. */
#define _POSIX_C_SOURCE 200809L
#include <fcntl.h>
#include <pthread.h>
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

struct table {
	struct stat_ slot[SLOTS];
	struct stat_ *used[SLOTS];
	size_t nused;
};

struct job {
	const char *lo, *hi;
	struct table *t;
};

static struct stat_ *find(struct table *t, const char *name, size_t len)
{
	uint64_t h = 1469598103934665603u;
	size_t i;

	for (i = 0; i < len; i++)
		h = (h ^ (unsigned char)name[i]) * 1099511628211u;
	for (i = h & (SLOTS - 1);; i = (i + 1) & (SLOTS - 1)) {
		struct stat_ *s = &t->slot[i];

		if (!s->name) {
			s->name = name;
			s->len = len;
			s->min = 1 << 30;
			s->max = -(1 << 30);
			t->used[t->nused++] = s;
			return s;
		}
		if (s->len == len && memcmp(s->name, name, len) == 0)
			return s;
	}
}

static void *work(void *arg)
{
	struct job *j = arg;
	const char *p = j->lo, *end = j->hi;

	while (p < end) {
		const char *semi = memchr(p, ';', (size_t)(end - p));
		struct stat_ *s;
		int t = 0, neg;

		if (!semi)
			break;
		s = find(j->t, p, (size_t)(semi - p));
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
	return NULL;
}

/* the start of the first line at or after p */
static const char *line_start(const char *data, const char *p, const char *end)
{
	while (p > data && p < end && p[-1] != '\n')
		p++;
	return p;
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
	struct table *all;
	struct job *jobs;
	pthread_t *th;
	struct stat st;
	const char *data;
	size_t i, k, size;
	int fd, n = 1;

	if (argc == 4 && strcmp(argv[1], "-j") == 0)
		n = atoi(argv[2]), argv += 2;
	else if (argc != 2)
		n = 0;
	if (n < 1) {
		fprintf(stderr, "usage: 1brc [-j WORKERS] FILE\n");
		return 2;
	}
	fd = open(argv[1], O_RDONLY);
	if (fd < 0 || fstat(fd, &st) != 0) {
		perror(argv[1]);
		return 1;
	}
	size = (size_t)st.st_size;
	data = size ? mmap(NULL, size, PROT_READ, MAP_PRIVATE, fd, 0) : "";
	if (data == MAP_FAILED) {
		perror("mmap");
		return 1;
	}
	all = calloc((size_t)n + 1, sizeof *all); /* all[n]: the merged table */
	jobs = calloc((size_t)n, sizeof *jobs);
	th = calloc((size_t)n, sizeof *th);
	if (!all || !jobs || !th) {
		perror("calloc");
		return 1;
	}
	for (i = 0; i < (size_t)n; i++) {
		jobs[i].lo = line_start(data, data + size / n * i, data + size);
		jobs[i].hi = i == (size_t)n - 1 ? data + size : line_start(data, data + size / n * (i + 1), data + size);
		jobs[i].t = &all[i];
		if (pthread_create(&th[i], NULL, work, &jobs[i]) != 0) {
			perror("pthread_create");
			return 1;
		}
	}
	for (i = 0; i < (size_t)n; i++) {
		pthread_join(th[i], NULL);
		for (k = 0; k < all[i].nused; k++) {
			const struct stat_ *s = all[i].used[k];
			struct stat_ *m = find(&all[n], s->name, s->len);

			if (s->min < m->min)
				m->min = s->min;
			if (s->max > m->max)
				m->max = s->max;
			m->sum += s->sum;
			m->n += s->n;
		}
	}
	qsort(all[n].used, all[n].nused, sizeof all[n].used[0], by_name);
	putchar('{');
	for (i = 0; i < all[n].nused; i++) {
		const struct stat_ *s = all[n].used[i];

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
