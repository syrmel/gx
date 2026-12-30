/* ini_bugs.c: a configuration loader on inih with arenas, correct with
 * -DBUG=0, and with one lifetime slip with -DBUG=1 to 4
 * (tests/corpus/LOG-carena.md; tests/corpus/carena.sh). Entries are kept in
 * an arena that lives as long as the configuration; the handler's temporary
 * text is in a scratch arena reset at each call.
 * usage: ini_bugs FILE   each call's "section.name", a header when the
 * section changes, then every entry kept. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "arena.h"
#include "ini.h"

#ifndef BUG
#define BUG 0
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

static int handler(void *user, const char *section, const char *name, const char *value)
{
	struct config *c = user;
	struct entry *e;
	size_t n;
	char *key;
	int changed;

	arena_reset(&c->scratch);
	changed = !c->prev || strcmp(c->prev, section);
	n = strlen(section) + strlen(name) + 2;
	key = arena_alloc(&c->scratch, n);
	snprintf(key, n, "%s.%s", section, name);
	if (changed) {
		printf("[%s]\n", section);
#if BUG == 3
		/* the arena scoped to a section, while the list keeps them all */
		arena_reset(&c->mem);
#endif
	}
	puts(key);
	e = arena_alloc(&c->mem, sizeof *e);
	e->next = NULL;
	e->section = arena_strdup(&c->mem, section);
	e->name = arena_strdup(&c->mem, name);
#if BUG == 2
	e->value = value; /* lies in the parser's line */
#else
	e->value = value ? arena_strdup(&c->mem, value) : NULL;
#endif
	*c->tail = e;
	c->tail = &e->next;
#if BUG == 1
	c->prev = section; /* the parser's buffer, overwritten by the next one */
#elif BUG == 4
	c->prev = arena_strdup(&c->scratch, section);
#else
	if (changed)
		c->prev = e->section;
#endif
	return 1;
}

int main(int argc, char **argv)
{
	struct config c = {0};
	struct entry *e;
	FILE *f;
	char *buf;
	long n;

	if (argc != 2 || !(f = fopen(argv[1], "rb"))) {
		fprintf(stderr, "usage: ini_bugs FILE\n");
		return 2;
	}
	fseek(f, 0, SEEK_END);
	n = ftell(f);
	rewind(f);
	buf = malloc(n + 1);
	if (!buf || fread(buf, 1, n, f) != (size_t)n)
		return 2;
	fclose(f);
	c.tail = &c.first;
	printf("e=%d\n", ini_parse_string_length(buf, (size_t)n, handler, &c));
	for (e = c.first; e; e = e->next)
		printf("%s %s %s\n", e->section, e->name, e->value ? e->value : "-");
	free(buf);
	arena_free(&c.mem);
	arena_free(&c.scratch);
	return 0;
}
