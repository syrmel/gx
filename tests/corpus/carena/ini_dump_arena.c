/* ini_dump_arena.c: ref/ini_dump.c's dump, from a handler that keeps what it
 * is given: section, name and value are copied into one arena per file and
 * printed after the parse (tests/corpus/LOG-carena.md). Its output must be
 * ini_dump's, in every configuration (tests/corpus/carena.sh). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "arena.h"
#include "ini.h"

struct call {
	struct call *next;
	const char *section, *name, *value;
	int lineno;
};

struct log {
	struct arena mem;
	struct call *first, **tail;
	int user;
};

#if INI_HANDLER_LINENO
static int keeper(void *user, const char *section, const char *name, const char *value, int lineno)
#else
static int keeper(void *user, const char *section, const char *name, const char *value)
#endif
{
	struct log *l = user;
	struct call *c = arena_alloc(&l->mem, sizeof *c);

	c->next = NULL;
	c->section = arena_strdup(&l->mem, section);
	c->name = name ? arena_strdup(&l->mem, name) : NULL;
	c->value = value ? arena_strdup(&l->mem, value) : NULL;
#if INI_HANDLER_LINENO
	c->lineno = lineno;
#else
	c->lineno = 0;
#endif
	*l->tail = c;
	l->tail = &c->next;
	if (!name || !value)
		return 1;
	return strcmp(name, "user") == 0 && strcmp(value, "parse_error") == 0 ? 0 : 1;
}

static void dump(const struct log *l)
{
	const char *prev = "";
	const struct call *c;

	for (c = l->first; c; c = c->next) {
		/* the original remembers at most 49 bytes of the last section */
		if (!c->name || strncmp(c->section, prev, 49) || strlen(c->section) > 49) {
			printf("... [%s]\n", c->section);
			prev = c->section;
		}
		if (!c->name)
			continue;
		printf("... %s%s%s;", c->name, c->value ? "=" : "", c->value ? c->value : "");
#if INI_HANDLER_LINENO
		printf("  line %d", c->lineno);
#endif
		putchar('\n');
	}
}

int main(int argc, char **argv)
{
	struct log l = {0};
	FILE *f;
	char *buf;
	long n;
	int e;

	if (argc != 2 || !(f = fopen(argv[1], "rb"))) {
		fprintf(stderr, "usage: ini_dump_arena FILE\n");
		return 2;
	}
	fseek(f, 0, SEEK_END);
	n = ftell(f);
	rewind(f);
	buf = malloc(n + 1);
	if (!buf || fread(buf, 1, n, f) != (size_t)n)
		return 2;
	fclose(f);
	l.tail = &l.first;
	e = ini_parse_string_length(buf, (size_t)n, keeper, &l);
	dump(&l);
	printf("e=%d user=%d\n", e, l.first ? 100 : 0);
	free(buf);
	arena_free(&l.mem);
	return 0;
}
