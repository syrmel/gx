/* corpusgen KIND N: input for make compare's corpus rows, on stdout. A fixed
 * seed and our own generator: the same bytes everywhere.
 *   text N   N lines of 0 to about 200 bytes: words, runs of spaces and tabs,
 *            blank lines, some UTF-8 of two and three bytes (nl, fold, paste)
 *   ini N    N lines of an INI file: sections, pairs, comments, inline
 *            comments, continuation lines, blank lines (inih)
 *   json N   one array of N objects with strings, numbers, nested arrays
 *            (jsmn)
 *   expr N   N lines, each an expression over numbers, x, y, z, operators,
 *            built-in functions and parentheses (tinyexpr)
 *   http N   N records of HTTP requests, responses and chunked bodies
 *            (picohttpparser) */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint64_t state = 0x9e3779b97f4a7c15u;

static unsigned pick(unsigned n)
{
	state ^= state << 13;
	state ^= state >> 7;
	state ^= state << 17;
	return (unsigned)(state % n);
}

static const char *const words[] = {
	"a", "of", "the", "line", "buffer", "arena", "pool", "pointer", "lifetime",
	"allocation", "compare", "program", "caf\303\251", "na\303\257ve",
	"\346\227\245\346\234\254", "x", "request", "daemon", "parse", "filter",
};

static const char *word(void)
{
	return words[pick(sizeof words / sizeof *words)];
}

static void text(long n)
{
	long i;

	for (i = 0; i < n; i++) {
		int left = pick(10) == 0 ? 0 : (int)pick(180);

		while (left > 0) {
			const char *w = word();

			fputs(w, stdout);
			left -= (int)strlen(w) + 1;
			if (pick(12) == 0)
				putchar('\t');
			else if (pick(20) == 0)
				fputs("    ", stdout);
			else
				putchar(' ');
		}
		putchar('\n');
	}
}

static void ini(long n)
{
	long i;

	for (i = 0; i < n; i++) {
		switch (pick(16)) {
		case 0: printf("[%s_%u]\n", word(), pick(1000)); break;
		case 1: printf("; %s %s %s\n", word(), word(), word()); break;
		case 2: printf("\n"); break;
		case 3: printf("    %s %s\n", word(), word()); break;
		case 4: printf("%s_%u = %s ; %s\n", word(), pick(1000), word(), word()); break;
		case 5: printf("  %s:%u  \n", word(), pick(100000)); break;
		default: printf("%s_%u=%s %s %u\n", word(), pick(1000), word(), word(), pick(100000)); break;
		}
	}
}

static void json(long n)
{
	long i;

	putchar('[');
	for (i = 0; i < n; i++)
		printf("%s{\"id\": %ld, \"name\": \"%s %s\", \"ok\": %s, \"score\": %u.%u, "
		       "\"tags\": [\"%s\", \"%s\\n\", \"\\u00e9\"], \"next\": {\"ref\": null, \"n\": [%u, %u, %u]}}",
		       i ? ",\n" : "", i, word(), word(), pick(2) ? "true" : "false", pick(1000), pick(100),
		       word(), word(), pick(10), pick(1000), pick(100000));
	puts("]");
}

static void term(int depth)
{
	static const char *const call[] = {"sin", "cos", "sqrt", "abs", "floor", "exp", "ln"};
	static const char *const op[] = {" + ", " - ", " * ", " / ", "^", " < ", " && "};

	switch (depth > 4 ? pick(2) : pick(8)) {
	case 0:
		printf("%u.%u", pick(100), pick(1000));
		break;
	case 1:
		putchar("xyz"[pick(3)]);
		break;
	case 2:
		printf("%s(", call[pick(sizeof call / sizeof *call)]);
		term(depth + 1);
		putchar(')');
		break;
	case 3:
		printf("pow(");
		term(depth + 1);
		printf(", %u)", pick(4));
		break;
	case 4:
		printf("-(");
		term(depth + 1);
		putchar(')');
		break;
	default:
		term(depth + 1);
		fputs(op[pick(sizeof op / sizeof *op)], stdout);
		term(depth + 1);
		break;
	}
}

static void expr(long n)
{
	long i;

	for (i = 0; i < n; i++) {
		term(0);
		fputs(" + ", stdout);
		term(0);
		putchar('\n');
	}
}

/* a record of tests/corpus/ref/pico_dump.c */
static void record(const char *mode, int a, int cap, const char *data, size_t len)
{
	printf("%s %d %d 0 %zu\n", mode, a, cap, len);
	fwrite(data, 1, len, stdout);
	putchar('\n');
}

static void http(long n)
{
	static const char *name[] = {"Host", "User-Agent", "Accept", "Accept-Language", "Accept-Encoding",
	                             "Cookie", "Connection", "Referer", "Cache-Control", "X-Request-Id"};
	static const char *value[] = {"example.com", "Mozilla/5.0 (X11; Linux x86_64; rv:120.0) Gecko/20100101 Firefox/120.0",
	                              "text/html,application/xhtml+xml,application/xml;q=0.9,*/*;q=0.8", "en-US,en;q=0.5",
	                              "gzip, deflate, br", "session=0123456789abcdef0123456789abcdef; theme=dark", "keep-alive",
	                              "https://example.com/some/earlier/page?with=a&query=string", "no-cache", "7f3a9c"};
	static const char *method[] = {"GET", "POST", "PUT", "DELETE"};
	char b[4096];
	long i;

	for (i = 0; i < n; i++) {
		unsigned kind = pick(10), k = 3 + pick(8), j;
		int len;

		if (kind == 0) { /* a chunked body */
			len = 0;
			for (j = 0; j < k; j++) {
				unsigned size = 16 + pick(200);

				len += sprintf(b + len, "%x\r\n", size);
				memset(b + len, 'a' + (int)pick(26), size);
				len += (int)size;
				len += sprintf(b + len, "\r\n");
			}
			len += sprintf(b + len, "0\r\n");
			record("chunk", 0, 0, b, (size_t)len);
			continue;
		}
		if (kind < 3)
			len = sprintf(b, "HTTP/1.1 %u OK\r\n", 200 + pick(5));
		else
			len = sprintf(b, "%s /path/%u/item?id=%u&sort=name HTTP/1.1\r\n", method[pick(4)], pick(1000), pick(100000));
		for (j = 0; j < k; j++)
			len += sprintf(b + len, "%s: %s\r\n", name[j], value[j]);
		len += sprintf(b + len, "\r\n");
		record(kind < 3 ? "resp" : "req", 0, 64, b, (size_t)len);
	}
}

int main(int argc, char **argv)
{
	char *end;
	long n;

	if (argc != 3 || (n = strtol(argv[2], &end, 10)) < 0 || *end) {
		fprintf(stderr, "usage: corpusgen text|ini|json|expr|http N\n");
		return 2;
	}
	if (!strcmp(argv[1], "text"))
		text(n);
	else if (!strcmp(argv[1], "ini"))
		ini(n);
	else if (!strcmp(argv[1], "json"))
		json(n);
	else if (!strcmp(argv[1], "expr"))
		expr(n);
	else if (!strcmp(argv[1], "http"))
		http(n);
	else
		return fprintf(stderr, "corpusgen: unknown kind %s\n", argv[1]), 2;
	return ferror(stdout) || fflush(stdout) ? 1 : 0;
}
