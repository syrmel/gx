#include <stdlib.h>
#include <string.h>
#include "tidy.h"
#include "util.h"

/* The emitter writes every runtime helper and every function of every module;
 * this pass keeps what the program can reach, like a linker's
 * --gc-sections, and drops #line directives that change nothing.
 *
 * It relies on the emitter's layout. At the start of a line (column 0):
 *   static ...(...);           a prototype
 *   static ...(...) { ... }    a definition on one line
 *   static ...(...)            a definition, up to the next line that is "}"
 *   static T name...;          data on one line (name: before "=", "[" or ";")
 * A function's name is the identifier before the first "(". Everything else is a
 * root, as are non-static functions (main, C functions defined in G,
 * gxr_arena_free). A definition or data is kept if its name appears in a
 * root or in a kept one: identifiers are matched as words anywhere, comments and
 * strings included, which can only keep more. */

struct line {
	const char *s;
	size_t len;
};

enum { L_ROOT, L_PROTO, L_DEF, L_DATA };

struct item {
	int kind;      /* L_ROOT, L_PROTO, L_DEF, L_DATA */
	size_t first;  /* its lines: [first, end) */
	size_t end;
	const char *name; /* L_PROTO, L_DEF, L_DATA: what it declares */
	size_t nlen;
	int kept;
};

/* identifier set: open addressing over (pointer, length) words */
struct set {
	struct line *slot;
	size_t cap, n;
};

static size_t hash_word(const char *s, size_t n)
{
	size_t h = 5381, i;

	for (i = 0; i < n; i++)
		h = h * 33 + (unsigned char)s[i];
	return h;
}

static int set_add(struct set *t, const char *s, size_t n);

static void set_grow(struct set *t)
{
	struct set old = *t;
	size_t i;

	t->cap = old.cap ? old.cap * 2 : 1024;
	t->slot = calloc(t->cap, sizeof *t->slot);
	if (!t->slot)
		die("out of memory");
	t->n = 0;
	for (i = 0; i < old.cap; i++)
		if (old.slot[i].s)
			set_add(t, old.slot[i].s, old.slot[i].len);
	free(old.slot);
}

/* 1 if the word was new */
static int set_add(struct set *t, const char *s, size_t n)
{
	size_t i;

	if (2 * (t->n + 1) > t->cap)
		set_grow(t);
	for (i = hash_word(s, n) & (t->cap - 1); t->slot[i].s; i = (i + 1) & (t->cap - 1))
		if (t->slot[i].len == n && memcmp(t->slot[i].s, s, n) == 0)
			return 0;
	t->slot[i].s = s;
	t->slot[i].len = n;
	t->n++;
	return 1;
}

static int set_has(const struct set *t, const char *s, size_t n)
{
	size_t i;

	if (!t->cap)
		return 0;
	for (i = hash_word(s, n) & (t->cap - 1); t->slot[i].s; i = (i + 1) & (t->cap - 1))
		if (t->slot[i].len == n && memcmp(t->slot[i].s, s, n) == 0)
			return 1;
	return 0;
}

static int word_start(int c)
{
	return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
}

static int word_char(int c)
{
	return word_start(c) || (c >= '0' && c <= '9');
}

/* every identifier of the lines into the set */
static void add_words(struct set *t, const struct line *l, size_t first, size_t end)
{
	size_t k, i, j;

	for (k = first; k < end; k++)
		for (i = 0; i < l[k].len; i = j) {
			j = i + 1;
			if (!word_start((unsigned char)l[k].s[i]) || (i && word_char((unsigned char)l[k].s[i - 1])))
				continue;
			while (j < l[k].len && word_char((unsigned char)l[k].s[j]))
				j++;
			set_add(t, l[k].s + i, j - i);
		}
}

static int starts(const struct line *l, const char *p)
{
	size_t n = strlen(p);

	return l->len >= n && memcmp(l->s, p, n) == 0;
}

static int ends(const struct line *l, const char *p)
{
	size_t n = strlen(p);

	return l->len >= n && memcmp(l->s + l->len - n, p, n) == 0;
}

/* the identifier before the first '(' of a static function's first line */
static int fn_name(const struct line *l, const char **name, size_t *n)
{
	const char *p = memchr(l->s, '(', l->len), *q;

	if (!p)
		return 0;
	q = p;
	while (q > l->s && word_char((unsigned char)q[-1]))
		q--;
	if (q == p)
		return 0;
	*name = q;
	*n = (size_t)(p - q);
	return 1;
}

/* the name static data declares: the last identifier before "=", "[" or ";"
 * (0 for several declarators, "static T a, b;": kept as a root) */
static int data_name(const struct line *l, const char **name, size_t *n)
{
	const char *p = l->s, *e = l->s + l->len, *q;

	while (p < e && *p != '=' && *p != '[' && *p != ';')
		if (*p++ == ',')
			return 0;
	while (p > l->s && !word_char((unsigned char)p[-1]))
		p--;
	q = p;
	while (q > l->s && word_char((unsigned char)q[-1]))
		q--;
	if (q == p)
		return 0;
	*name = q;
	*n = (size_t)(p - q);
	return 1;
}

/* #line N "file": N and the file text (quotes included); 0 if not one */
static int line_directive(const struct line *l, long *num, const char **file, size_t *flen)
{
	const char *p = l->s + 6, *e = l->s + l->len;

	if (!starts(l, "#line "))
		return 0;
	*num = 0;
	while (p < e && *p >= '0' && *p <= '9')
		*num = *num * 10 + (*p++ - '0');
	while (p < e && *p == ' ')
		p++;
	*file = p;
	*flen = (size_t)(e - p);
	return 1;
}

void tidy_c(const char *text, size_t len, FILE *out)
{
	struct line *l;
	struct item *it;
	size_t nl = 0, cap = 1024, ni = 0, k, i;
	const char *p = text, *end = text + len;
	struct set words = { NULL, 0, 0 };
	int changed;
	long cur = -1, num;
	const char *cur_file = NULL, *file;
	size_t cur_flen = 0, flen;

	l = malloc(cap * sizeof *l);
	if (!l)
		die("out of memory");
	while (p < end) {
		const char *nlp = memchr(p, '\n', (size_t)(end - p));
		size_t n = nlp ? (size_t)(nlp - p) : (size_t)(end - p);

		if (nl == cap) {
			cap *= 2;
			l = realloc(l, cap * sizeof *l);
			if (!l)
				die("out of memory");
		}
		l[nl].s = p;
		l[nl++].len = n;
		p += n + 1;
	}

	/* items */
	it = malloc((nl + 1) * sizeof *it);
	if (!it)
		die("out of memory");
	for (k = 0; k < nl; k = it[ni++].end) {
		struct item *t = &it[ni];
		struct line code = l[k]; /* the line without a trailing comment */
		const char *cm = code.len > 2 && ends(&code, "*/") ? strstr(code.s, "/*") : NULL;

		if (cm && cm < code.s + code.len) {
			code.len = (size_t)(cm - code.s);
			while (code.len && code.s[code.len - 1] == ' ')
				code.len--;
		}

		t->first = k;
		t->end = k + 1;
		t->kind = L_ROOT;
		t->kept = 1;
		if (!starts(&code, "static "))
			continue;
		if (!fn_name(&code, &t->name, &t->nlen) || memchr(code.s, '=', (size_t)(t->name - code.s)) ||
		    (ends(&code, ";") && !ends(&code, ");"))) { /* data: static T x = ..., static T x; */
			if (ends(&code, ";") && data_name(&code, &t->name, &t->nlen)) {
				t->kind = L_DATA;
				t->kept = 0;
			}
			continue;
		}
		if (ends(&code, ");")) {
			t->kind = L_PROTO;
		} else if (ends(&code, "}")) {
			t->kind = L_DEF;
		} else {
			size_t j = k + 1;

			while (j < nl && !(l[j].len == 1 && l[j].s[0] == '}'))
				j++;
			if (j == nl)
				continue; /* not the layout this pass knows: keep it */
			t->kind = L_DEF;
			t->end = j + 1;
		}
		t->kept = 0;
	}

	/* reachability: the roots' words, then definitions they name, to a fixpoint */
	for (i = 0; i < ni; i++)
		if (it[i].kind == L_ROOT)
			add_words(&words, l, it[i].first, it[i].end);
	do {
		changed = 0;
		for (i = 0; i < ni; i++)
			if ((it[i].kind == L_DEF || it[i].kind == L_DATA) && !it[i].kept &&
			    set_has(&words, it[i].name, it[i].nlen)) {
				it[i].kept = 1;
				add_words(&words, l, it[i].first, it[i].end);
				changed = 1;
			}
	} while (changed);
	for (i = 0; i < ni; i++)
		if (it[i].kind == L_PROTO)
			it[i].kept = set_has(&words, it[i].name, it[i].nlen);
	/* a comment line right above something dropped goes with it (not a
	 * section heading) */
	for (i = 1; i < ni; i++)
		if (!it[i].kept && it[i - 1].kind == L_ROOT && starts(&l[it[i - 1].first], "/*") &&
		    !starts(&l[it[i - 1].first], "/* ----") && ends(&l[it[i - 1].first], "*/"))
			it[i - 1].kept = 0;

	/* write what is kept; a #line goes only where the line it names isn't the
	 * line the compiler would count to anyway, and not right before another */
	for (i = 0; i < ni; i++) {
		if (!it[i].kept)
			continue;
		for (k = it[i].first; k < it[i].end; k++) {
			if (line_directive(&l[k], &num, &file, &flen)) {
				size_t i2 = i, k2 = k + 1;
				long n2;
				const char *f2;
				size_t fl2;

				/* the next kept line */
				while (i2 < ni && (!it[i2].kept || k2 >= it[i2].end)) {
					i2++;
					if (i2 < ni)
						k2 = it[i2].first;
				}
				if (i2 < ni && line_directive(&l[k2], &n2, &f2, &fl2))
					continue;
				if (num == cur && cur_file && flen == cur_flen && memcmp(file, cur_file, flen) == 0)
					continue;
				cur = num;
				cur_file = file;
				cur_flen = flen;
			} else if (cur >= 0) {
				cur++;
			}
			fwrite(l[k].s, 1, l[k].len, out);
			fputc('\n', out);
		}
	}
	free(words.slot);
	free(it);
	free(l);
}
