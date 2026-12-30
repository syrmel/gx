/* ini_rare.c: the inih loader of ini_bugs.c with its slips behind a guard
 * (tests/corpus/LOG-rarepath.md; tests/corpus/rarepath.sh). -DTIER=0 to 4 is
 * the guard (5: any of 1 to 4), -DBUG=2 or 3 the slip (0: the correct loader). usage:
 * ini_rare FILE, or with -DFUZZ a libFuzzer target that takes the file's
 * bytes. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "arena.h"
#include "ini.h"

#ifndef BUG
#define BUG 0
#endif
#ifndef TIER
#define TIER 0
#endif

struct entry {
	struct entry *next;
	const char *section, *name, *value;
};

struct config {
	struct arena mem, scratch;
	struct entry *first, **tail;
	const char *prev; /* the last section seen */
};

static FILE *out;

/* has an earlier entry this section, which is only now opened again */
static int again(const struct config *c, const char *section, int changed)
{
	const struct entry *e;

	if (changed)
		for (e = c->first; e; e = e->next)
			if (!strcmp(e->section, section))
				return 1;
	return 0;
}

static int guard(const struct config *c, const char *section, const char *value, int changed)
{
	(void)c, (void)section, (void)value, (void)changed;
#if TIER == 0
	return BUG == 3 ? changed : 1;
#elif TIER == 1
	return value && !*value;
#elif TIER == 2
	return value && strlen(value) > 100;
#elif TIER == 3
	return !strcmp(section, "include");
#elif TIER == 4
	return again(c, section, changed);
#else /* any of the four: the correct loader under the fuzzer */
	return (value && (!*value || strlen(value) > 100)) || !strcmp(section, "include") ||
	       again(c, section, changed);
#endif
}

static int handler(void *user, const char *section, const char *name, const char *value)
{
	struct config *c = user;
	struct entry *e;
	size_t n;
	char *key;
	int changed, rare;

	arena_reset(&c->scratch);
	changed = !c->prev || strcmp(c->prev, section);
	n = strlen(section) + strlen(name) + 2;
	key = arena_alloc(&c->scratch, n);
	snprintf(key, n, "%s.%s", section, name);
	if (changed)
		fprintf(out, "[%s]\n", section);
	rare = guard(c, section, value, changed);
	if (rare) {
		fputs("rare\n", out);
#if BUG == 3
		/* the entries dropped, while the list keeps them all */
		arena_reset(&c->mem);
#endif
	}
	fprintf(out, "%s\n", key);
	e = arena_alloc(&c->mem, sizeof *e);
	e->next = NULL;
	e->section = arena_strdup(&c->mem, section);
	e->name = arena_strdup(&c->mem, name);
#if BUG == 2
	if (rare)
		e->value = value; /* lies in the parser's line */
	else
#endif
		e->value = value ? arena_strdup(&c->mem, value) : NULL;
	*c->tail = e;
	c->tail = &e->next;
	if (changed)
		c->prev = e->section;
	return 1;
}

static void load(const char *buf, size_t n)
{
	struct config c = {0};
	struct entry *e;

	c.tail = &c.first;
	fprintf(out, "e=%d\n", ini_parse_string_length(buf, n, handler, &c));
	for (e = c.first; e; e = e->next)
		fprintf(out, "%s %s %s\n", e->section, e->name, e->value ? e->value : "-");
	arena_free(&c.mem);
	arena_free(&c.scratch);
}

#ifdef FUZZ
int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
	if (!out && !(out = fopen("/dev/null", "w")))
		abort();
	load((const char *)data, size);
	return 0;
}
#else
int main(int argc, char **argv)
{
	FILE *f;
	char *buf;
	long n;

	if (argc != 2 || !(f = fopen(argv[1], "rb"))) {
		fprintf(stderr, "usage: ini_rare FILE\n");
		return 2;
	}
	fseek(f, 0, SEEK_END);
	n = ftell(f);
	rewind(f);
	buf = malloc(n + 1);
	if (!buf || fread(buf, 1, n, f) != (size_t)n)
		return 2;
	fclose(f);
	out = stdout;
	load(buf, n);
	free(buf);
	return 0;
}
#endif
