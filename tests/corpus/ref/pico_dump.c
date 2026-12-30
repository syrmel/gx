/* pico_dump: a driver for the original picohttpparser (tests/corpus/SOURCES,
 * fetched by tests/corpus/fetch.sh), the oracle of
 * tests/corpus/picohttpparser.sh; tests/corpus/picohttpparser/dump.gx prints
 * the same for the port. The driver is this project's; it only calls the
 * original's API.
 *
 * FILE is a run of records: "MODE A CAP CONSUME LEN\n", LEN bytes, "\n".
 *   req resp hdrs  parsed with room for CAP headers and last_len A
 *   chunk          decoded in pieces of A bytes (0: at once), consume_trailer
 *                  CONSUME
 * Strings are printed as length:hash. "bench N FILE" is the benchmark (make
 * compare): the records parsed N times, the results summed. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "picohttpparser.h"

#define MAXCAP 64

struct rec {
	char mode[8];
	long a, cap, consume;
	size_t len;
	const char *data;
};

static uint64_t hash(const char *p, size_t n)
{
	uint64_t h = 14695981039346656037u;

	while (n--)
		h = (h ^ (unsigned char)*p++) * 1099511628211u;
	return h;
}

static void str(const char *name, const char *p, size_t n)
{
	if (!p)
		printf(" %s -", name);
	else
		printf(" %s %zu:%llu", name, n, (unsigned long long)hash(p, n));
}

static void headers_out(const struct phr_header *h, size_t n)
{
	size_t i;

	printf(" n %zu\n", n);
	for (i = 0; i < n; i++) {
		printf("h");
		str("name", h[i].name, h[i].name_len);
		str("value", h[i].value, h[i].value_len);
		printf("\n");
	}
}

/* a copy of exactly len bytes, so a sanitizer sees a read past the end */
static char *exact(const struct rec *r)
{
	char *p = malloc(r->len ? r->len : 1);

	if (!p)
		exit(2);
	memcpy(p, r->data, r->len);
	return p;
}

static long long parse(const struct rec *r, const char *buf, int print)
{
	struct phr_header h[MAXCAP];
	const char *method, *path, *msg;
	size_t method_len, path_len, msg_len, n = (size_t)r->cap, i;
	int ret, minor, status;
	long long sum;

	memset(h, 0, sizeof h);
	if (!strcmp(r->mode, "req")) {
		ret = phr_parse_request(buf, r->len, &method, &method_len, &path, &path_len, &minor, h, &n, (size_t)r->a);
		sum = ret + minor + (long long)(method_len + path_len);
		if (print) {
			printf("req %d minor %d", ret, minor);
			str("method", method, method_len);
			str("path", path, path_len);
		}
	} else if (!strcmp(r->mode, "resp")) {
		ret = phr_parse_response(buf, r->len, &minor, &status, &msg, &msg_len, h, &n, (size_t)r->a);
		sum = ret + minor + status + (long long)msg_len;
		if (print) {
			printf("resp %d minor %d status %d", ret, minor, status);
			str("msg", msg, msg_len);
		}
	} else {
		ret = phr_parse_headers(buf, r->len, h, &n, (size_t)r->a);
		sum = ret;
		if (print)
			printf("hdrs %d", ret);
	}
	for (i = 0; i < n; i++)
		sum += (long long)(h[i].name_len + h[i].value_len);
	if (print)
		headers_out(h, n);
	return sum + (long long)n;
}

static long long chunk(const struct rec *r, char *buf, int print)
{
	struct phr_chunked_decoder d = {0};
	size_t off = 0, ready = 0;
	long long sum = 0;

	d.consume_trailer = (char)r->consume;
	do {
		size_t k = r->len - off, size;
		long ret;

		if (r->a && (size_t)r->a < k)
			k = (size_t)r->a;
		memmove(buf + ready, r->data + off, k);
		off += k;
		size = k;
		ret = (long)phr_decode_chunked(&d, buf + ready, &size);
		ready += size;
		sum += ret + (long long)size;
		if (print) {
			printf("chunk %ld size %zu data %d hex %d state %d read %llu over %llu left %llu hash %llu", ret, size,
			       phr_decode_chunked_is_in_data(&d), d._hex_count, d._state, (unsigned long long)d._total_read,
			       (unsigned long long)d._total_overhead, (unsigned long long)d.bytes_left_in_chunk,
			       (unsigned long long)hash(buf, ready));
			if (ret >= 0)
				printf(" rest %llu", (unsigned long long)hash(buf + ready, (size_t)ret));
			printf("\n");
		}
		if (ret != -2)
			break;
	} while (off < r->len);
	return sum + (long long)ready;
}

static char *slurp(const char *path, size_t *len)
{
	FILE *f = fopen(path, "rb");
	char *p;
	long n;

	if (!f || fseek(f, 0, SEEK_END) || (n = ftell(f)) < 0 || fseek(f, 0, SEEK_SET)) {
		perror(path);
		exit(2);
	}
	p = malloc((size_t)n + 1);
	if (!p || fread(p, 1, (size_t)n, f) != (size_t)n)
		exit(2);
	fclose(f);
	p[n] = 0;
	*len = (size_t)n;
	return p;
}

static size_t records(const char *p, size_t len, struct rec **out)
{
	const char *end = p + len;
	struct rec *v = NULL;
	size_t n = 0, cap = 0;

	while (p < end) {
		struct rec r;
		const char *nl = memchr(p, '\n', (size_t)(end - p));
		char line[96] = ""; /* sscanf measures what it is given: only the line */

		if (nl && (size_t)(nl - p) < sizeof line)
			memcpy(line, p, (size_t)(nl - p));
		if (!nl || sscanf(line, "%7s %ld %ld %ld %zu", r.mode, &r.a, &r.cap, &r.consume, &r.len) != 5 ||
		    r.cap < 0 || r.cap > MAXCAP || r.len >= (size_t)(end - nl - 1)) {
			fprintf(stderr, "pico_dump: bad record %zu\n", n);
			exit(2);
		}
		r.data = nl + 1;
		p = r.data + r.len + 1;
		if (n == cap) {
			cap = cap ? 2 * cap : 64;
			v = realloc(v, cap * sizeof *v);
			if (!v)
				exit(2);
		}
		v[n++] = r;
	}
	*out = v;
	return n;
}

int main(int argc, char **argv)
{
	int bench = argc == 4 && !strcmp(argv[1], "bench");
	long times = bench ? atol(argv[2]) : 1, t;
	long long sum = 0;
	struct rec *v;
	size_t len, n, i, big = 1;
	char *text, *scratch;

	if (!bench && argc != 2) {
		fprintf(stderr, "usage: pico_dump FILE | bench N FILE\n");
		return 2;
	}
	text = slurp(argv[argc - 1], &len);
	n = records(text, len, &v);
	for (i = 0; i < n; i++)
		if (v[i].len > big)
			big = v[i].len;
	scratch = malloc(big);
	if (!scratch)
		return 2;
	for (t = 0; t < times; t++) {
		for (i = 0; i < n; i++) {
			if (!strcmp(v[i].mode, "chunk")) {
				if (bench) {
					sum += chunk(&v[i], scratch, 0);
				} else {
					char *b = exact(&v[i]);

					chunk(&v[i], b, 1);
					free(b);
				}
			} else if (bench) {
				sum += parse(&v[i], v[i].data, 0);
			} else {
				char *b = exact(&v[i]);

				parse(&v[i], b, 1);
				free(b);
			}
		}
	}
	if (bench)
		printf("records %zu sum %lld\n", n, sum);
	free(scratch);
	free(v);
	free(text);
	return 0;
}
