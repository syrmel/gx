/* wordfreq FILE: how many different words FILE has (split on spaces and
 * newlines), then the 10 most common, by count then by bytes. One thread,
 * the file mapped, an open-addressing table keyed by FNV-1a that doubles
 * when half full. */
#define _POSIX_C_SOURCE 200809L
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>

struct entry {
	const char *w;
	size_t len;
	long n;
};

static struct entry *slot;
static size_t cap = 1024, used;

static uint64_t hash(const char *w, size_t len)
{
	uint64_t h = 1469598103934665603u;
	size_t i;

	for (i = 0; i < len; i++)
		h = (h ^ (unsigned char)w[i]) * 1099511628211u;
	return h;
}

static struct entry *find(const char *w, size_t len)
{
	size_t i;

	for (i = hash(w, len) & (cap - 1);; i = (i + 1) & (cap - 1))
		if (!slot[i].w || (slot[i].len == len && memcmp(slot[i].w, w, len) == 0))
			return &slot[i];
}

static void grow(void)
{
	struct entry *old = slot;
	size_t n = cap, i;

	cap *= 2;
	slot = calloc(cap, sizeof *slot);
	if (!slot) {
		perror("calloc");
		exit(1);
	}
	for (i = 0; i < n; i++)
		if (old[i].w)
			*find(old[i].w, old[i].len) = old[i];
	free(old);
}

static int by_count(const void *a, const void *b)
{
	const struct entry *x = a, *y = b;
	int c;

	if (x->n != y->n)
		return x->n < y->n ? 1 : -1;
	c = memcmp(x->w, y->w, x->len < y->len ? x->len : y->len);
	return c ? c : (x->len > y->len) - (x->len < y->len);
}

int main(int argc, char **argv)
{
	const char *p, *end;
	struct entry *list;
	struct stat st;
	size_t i, k;
	int fd;

	if (argc != 2) {
		fprintf(stderr, "usage: wordfreq FILE\n");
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
	slot = calloc(cap, sizeof *slot);
	if (!slot)
		return 1;
	while (p < end) {
		const char *w;
		struct entry *e;

		while (p < end && (*p == ' ' || *p == '\n'))
			p++;
		if (p == end)
			break;
		for (w = p; p < end && *p != ' ' && *p != '\n'; p++)
			;
		e = find(w, (size_t)(p - w));
		if (!e->w) {
			e->w = w;
			e->len = (size_t)(p - w);
			if (++used * 2 > cap) {
				grow();
				e = find(w, (size_t)(p - w));
			}
		}
		e->n++;
	}
	list = malloc(used * sizeof *list);
	if (!list && used)
		return 1;
	for (i = k = 0; i < cap; i++)
		if (slot[i].w)
			list[k++] = slot[i];
	qsort(list, used, sizeof *list, by_count);
	printf("%zu different words\n", used);
	for (i = 0; i < used && i < 10; i++)
		printf("%ld %.*s\n", list[i].n, (int)list[i].len, list[i].w);
	return 0;
}
