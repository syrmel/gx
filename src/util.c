#include <errno.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "util.h"

void die(const char *fmt, ...)
{
	va_list ap;

	fflush(stdout);
	va_start(ap, fmt);
	vfprintf(stderr, fmt, ap);
	va_end(ap);
	fputc('\n', stderr);
	exit(1);
}

void *xrealloc(void *p, size_t n)
{
	p = realloc(p, n ? n : 1);
	if (!p)
		die("out of memory (%lu bytes)", (unsigned long)n);
	return p;
}

char *read_file(const char *path, size_t *len)
{
	FILE *f = strcmp(path, "-") ? fopen(path, "rb") : stdin;
	size_t cap = 4096, n = 0, r;
	char *buf;

	if (!f)
		die("%s: %s", path, strerror(errno));
	buf = xrealloc(NULL, cap);
	for (;;) {
		if (n + 1 >= cap) {
			if (cap > SIZE_MAX / 2)
				die("%s: file too large", path);
			cap *= 2;
			buf = xrealloc(buf, cap);
		}
		r = fread(buf + n, 1, cap - n - 1, f);
		if (r == 0)
			break;
		n += r;
	}
	if (ferror(f))
		die("%s: read error", path);
	if (f != stdin)
		fclose(f);
	if (memchr(buf, '\0', n))
		die("%s: contains a NUL byte", path);
	buf[n] = '\0';
	*len = n;
	return buf;
}

/* Optimal string alignment distance; names longer than 63 are never near */
static int edit_distance(const char *a, const char *b)
{
	size_t la = strlen(a), lb = strlen(b), i, j;
	int d[3][64];

	if (la > 63 || lb > 63)
		return 99;
	for (j = 0; j <= lb; j++)
		d[0][j] = (int)j;
	for (i = 1; i <= la; i++) {
		int *cur = d[i % 3], *prev = d[(i - 1) % 3], *pp = d[(i + 1) % 3]; /* (i + 1) % 3 is i - 2 */

		cur[0] = (int)i;
		for (j = 1; j <= lb; j++) {
			int c = a[i - 1] == b[j - 1] ? 0 : 1, m = prev[j - 1] + c;

			if (prev[j] + 1 < m)
				m = prev[j] + 1;
			if (cur[j - 1] + 1 < m)
				m = cur[j - 1] + 1;
			if (i > 1 && j > 1 && a[i - 1] == b[j - 2] && a[i - 2] == b[j - 1] && pp[j - 2] + 1 < m)
				m = pp[j - 2] + 1;
			cur[j] = m;
		}
	}
	return d[la % 3][lb];
}

const char *nearest(const char *name, const char *const *cand, size_t n)
{
	size_t len = strlen(name);
	int best = len <= 2 ? 1 : len <= 5 ? 2 : 3; /* one more than the most allowed */
	const char *r = NULL;
	int tie = 0;
	size_t i;

	for (i = 0; i < n; i++) {
		int d;

		if (!cand[i] || strcmp(cand[i], name) == 0)
			continue;
		d = edit_distance(name, cand[i]);
		if (d < best) {
			best = d;
			r = cand[i];
			tie = 0;
		} else if (d == best && r && strcmp(cand[i], r) != 0) {
			tie = 1;
		}
	}
	return tie ? NULL : r;
}
