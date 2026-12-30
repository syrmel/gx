#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "arena.h"
#include "ast.h"
#include "cbound.h"
#include "check.h"
#include "emit.h"
#include "escape.h"
#include "fmt.h"
#include "index.h"
#include "lex.h"
#include "parse.h"
#include "util.h"
#include "version.h"
#include "vet.h"

static void dump_text(const char *s, size_t n)
{
	size_t i;

	for (i = 0; i < n; i++) {
		switch (s[i]) {
		case '\n': fputs("\\n", stdout); break;
		case '\t': fputs("\\t", stdout); break;
		case '\\': fputs("\\\\", stdout); break;
		default: putchar(s[i]);
		}
	}
}

static void dump_tokens(const char *path, const char *src)
{
	struct lexer lx;
	struct token t;

	lex_init(&lx, path, src);
	do {
		t = lex_next(&lx);
		printf("%d:%d\t%s\t", t.line, t.col, tok_name(t.kind));
		if (t.kind == T_SEMI && t.len == 0)
			fputs("(newline)", stdout);
		else
			dump_text(t.start, t.len);
		putchar('\n');
	} while (t.kind != T_END);
}

/* Line 1 of the C output: the libraries to link, -lNAME for every #link in
 * order without duplicates, and -lpthread for threads. Build tools read it
 * (sed -n 1p) instead of running gxc twice. */
static void print_links(FILE *out, const struct node *root)
{
	const struct node *n, *m;

	fputs("/* gx-link:", out);
	for (n = root->root.items; n; n = n->next) {
		if (n->kind != N_LINK)
			continue;
		for (m = root->root.items; m != n; m = m->next)
			if (m->kind == N_LINK && strcmp(m->raw.text, n->raw.text) == 0)
				break;
		if (m == n)
			fprintf(out, " -l%s", n->raw.text);
	}
	if (check_uses_threads() || check_uses_blocking())
		fputs(" -lpthread", out);
	fputs(" */\n", out);
	fprintf(out, "/* gx %s */\n", GX_VERSION); /* line 2 */
}

/* the C in t to out, each "#line GXC_OUTPUT" (the emitter's, after C
 * blocks) replaced by a #line naming out (name) at its own next line */
static void copy_output(FILE *t, FILE *out, const char *name)
{
	char buf[4096];
	long line = 0;
	int bol = 1;
	const char *p;

	rewind(t);
	while (fgets(buf, sizeof buf, t)) {
		size_t n = strlen(buf);

		if (bol && strcmp(buf, "#line GXC_OUTPUT\n") == 0) {
			fprintf(out, "#line %ld \"", line + 2);
			for (p = name; *p; p++) {
				if (*p == '"' || *p == '\\')
					fputc('\\', out);
				fputc(*p, out);
			}
			fputs("\"\n", out);
		} else {
			fputs(buf, out);
		}
		bol = n > 0 && buf[n - 1] == '\n';
		if (bol)
			line++;
	}
	if (ferror(t))
		die("gxc: error reading its temporary file");
}

/* dir of from + rel, with "./" and "x/.." steps removed (to load a file once) */
static char *join_path(struct arena *a, const char *from, const char *rel)
{
	size_t nd = 0, nr = strlen(rel), i, o = 0;
	const char *slash = strrchr(from, '/');
	char *buf, *out;

	if (rel[0] != '/' && slash)
		nd = (size_t)(slash - from) + 1;
	buf = arena_alloc(a, nd + nr + 1);
	memcpy(buf, from, nd);
	memcpy(buf + nd, rel, nr + 1);
	out = arena_alloc(a, nd + nr + 1);
	for (i = 0; buf[i];) {
		size_t j = i;

		while (buf[j] && buf[j] != '/')
			j++;
		if (j - i == 1 && buf[i] == '.') {
			/* skip "." */
		} else if (j - i == 2 && buf[i] == '.' && buf[i + 1] == '.' && o > 0 &&
		           !(o >= 2 && out[o - 1] == '.' && out[o - 2] == '.' && (o == 2 || out[o - 3] == '/'))) {
			while (o > 0 && out[o - 1] != '/') /* drop the last segment */
				o--;
			if (o > 1) /* and its slash, unless it is the root's */
				o--;
		} else if (j > i || i == 0) {
			if ((o > 0 && !(o == 1 && out[0] == '/')) || (i == 0 && j == 0))
				out[o++] = '/'; /* after the root "/" a segment needs none */
			memcpy(out + o, buf + i, j - i);
			o += j - i;
		}
		i = buf[j] ? j + 1 : j;
	}
	out[o] = '\0';
	return out;
}

/* import "dir/name.gx" binds `name`; it must be an identifier */
static const char *module_name(struct arena *a, const struct node *n)
{
	const char *b = strrchr(n->raw.text, '/'), *e;
	size_t k, i;

	b = b ? b + 1 : n->raw.text;
	e = strrchr(b, '.');
	k = e ? (size_t)(e - b) : strlen(b);
	for (i = 0; i < k; i++) {
		char ch = b[i];

		if (!((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || ch == '_' || (i && ch >= '0' && ch <= '9')))
			k = 0;
	}
	if (!k)
		die("%s:%d:%d: error: \"%s\" doesn't give a module name; name it: import name \"%s\" [" E3001 "]",
		    src_name(n->line), src_line(n->line), n->col, n->raw.text, n->raw.text);
	return arena_strndup(a, b, k);
}

static int readable(const char *path)
{
	FILE *f = fopen(path, "rb");

	if (f)
		fclose(f);
	return f != NULL;
}

/* G's root, the directory holding lib/: GX_ROOT; else next to this gxc (a
 * checkout: ROOT/gxc) or ../share/gx from it (installed: PREFIX/bin/gxc),
 * if it has lib/io.gx; else where make install said (GX_DEFAULT_ROOT).
 * NULL if none. */
static const char *find_root(struct arena *a, const char *argv0)
{
	const char *env = getenv("GX_ROOT"), *slash = strrchr(argv0, '/');
	const char *tries[2] = { "", "/../share/gx" };
	size_t i;

	if (env && *env)
		return env;
	for (i = 0; slash && i < 2; i++) {
		size_t n = (size_t)(slash - argv0), k = strlen(tries[i]);
		char *dir = arena_alloc(a, n + k + sizeof "/lib/io.gx");

		memcpy(dir, argv0, n);
		memcpy(dir + n, tries[i], k + 1);
		strcpy(dir + n + k, "/lib/io.gx");
		if (readable(dir)) {
			dir[n + k] = '\0';
			return dir;
		}
	}
#ifdef GX_DEFAULT_ROOT
	return GX_DEFAULT_ROOT;
#else
	return NULL;
#endif
}

static const char *gx_root;

/* may import "rel" come from G's library? (not /, ./ or ../ paths) */
static int std_ok(const char *rel)
{
	return rel[0] != '/' && strncmp(rel, "./", 2) != 0 && strncmp(rel, "../", 3) != 0;
}

/* dir/rel, normalised as join_path does */
static const char *under(struct arena *a, const char *dir, size_t len, const char *rel)
{
	char *d = arena_alloc(a, len + 2);

	memcpy(d, dir, len);
	strcpy(d + len, "/");
	return join_path(a, d, rel);
}

/* Where import "rel" in file from is: next to from; else, unless rel starts
 * with /, ./ or ../, under G's root (import "lib/io.gx" from anywhere), then
 * under each directory of GX_PATH (colon-separated) in order. G's library
 * comes before GX_PATH, so a directory there can't replace lib/io.gx. */
static const char *import_path(struct arena *a, const struct node *n)
{
	const char *rel = n->raw.text, *path = join_path(a, src_name(n->line), rel), *c, *e;
	const char *gxpath = getenv("GX_PATH");

	if (src_find(path) >= 0 || readable(path) || !std_ok(rel))
		return path;
	if (gx_root && (c = under(a, gx_root, strlen(gx_root), rel)) && (readable(c) || src_find(c) >= 0))
		return c;
	for (e = gxpath; e && *e; e = *e ? e + 1 : e) {
		const char *b = e;

		while (*e && *e != ':')
			e++;
		if (e > b && (c = under(a, b, (size_t)(e - b), rel)) && (readable(c) || src_find(c) >= 0))
			return c;
	}
	return path;
}

/* ' (did you mean "lib/strings.gx"?)' when a .gx file in the directory of the
 * path that wasn't found is the nearest to its name, else "": text is the
 * import as written, path where it was looked for */
static const char *near_file(struct arena *a, const char *text, const char *path)
{
	const char *slash = strrchr(path, '/'), *tslash = strrchr(text, '/');
	char *base = arena_strndup(a, slash ? slash + 1 : path, strlen(slash ? slash + 1 : path));
	char *dir = arena_strndup(a, path, slash ? (size_t)(slash - path) : 0);
	const char **cand = NULL;
	size_t n = 0, cap = 0;
	struct dirent *de;
	const char *r;
	DIR *d = opendir(slash ? dir : ".");
	char buf[1024];

	size_t bl = strlen(base);

	if (!d)
		return "";
	if (bl > 3 && strcmp(base + bl - 3, ".gx") == 0) /* stems: "b" and "a" are not near */
		base[bl - 3] = '\0';
	while ((de = readdir(d))) {
		size_t k = strlen(de->d_name);

		if (k < 4 || strcmp(de->d_name + k - 3, ".gx") != 0)
			continue;
		if (n == cap) {
			cap = cap ? cap * 2 : 64;
			cand = xrealloc(cand, cap * sizeof *cand);
		}
		cand[n++] = arena_strndup(a, de->d_name, k - 3);
	}
	closedir(d);
	r = nearest(base, cand, n);
	free(cand);
	if (!r)
		return "";
	snprintf(buf, sizeof buf, " (did you mean \"%.*s%s.gx\"?)", tslash ? (int)(tslash - text + 1) : 0, text, r);
	return arena_strndup(a, buf, strlen(buf));
}

/* Loads every imported file once, appending its declarations to root's list
 * (so their own imports are reached too). One namespace for all files. */
static void load_imports(struct arena *a, struct node *root)
{
	struct node *n, *tail;

	for (tail = root->root.items; tail && tail->next; tail = tail->next) {
	}
	for (n = root->root.items; n; n = n->next) {
		const char *path;
		struct node *sub;
		size_t len;

		if (n->kind != N_IMPORT)
			continue;
		path = import_path(a, n);
		if (!n->raw.name)
			n->raw.name = module_name(a, n);
		n->aux = src_find(path);
		if (n->aux >= 0)
			continue;
		{
			FILE *f = fopen(path, "rb");

			if (!f) {
				const char *gp = getenv("GX_PATH");
				const char *sug = near_file(a, n->raw.text, path);

				if (!*sug && std_ok(n->raw.text) && gx_root) { /* a library module: G's own directory too */
					char lib[1024];

					snprintf(lib, sizeof lib, "%s/%s", gx_root, n->raw.text);
					sug = near_file(a, n->raw.text, arena_strndup(a, lib, strlen(lib)));
				}
				int more = std_ok(n->raw.text) && gp && *gp;

				die("%s:%d:%d: error: cannot import \"%s\": %s (looked for %s%s%s%s%s)%s [" E3002 "]", src_name(n->line),
				    src_line(n->line), n->col, n->raw.text, strerror(errno), path,
				    !std_ok(n->raw.text) ? "" : gx_root ? ", and in G's library under " :
				    "; G's library wasn't found: set GX_ROOT", std_ok(n->raw.text) && gx_root ? gx_root : "",
				    more ? ", and in GX_PATH: " : "", more ? gp : "", sug);
			}
			fclose(f);
		}
		n->aux = src_count(); /* the index parse_file gives it */
		sub = parse_file(a, path, read_file(path, &len));
		if (!sub->root.items)
			continue;
		if (tail)
			tail->next = sub->root.items;
		else
			root->root.items = sub->root.items;
		for (tail = sub->root.items; tail->next; tail = tail->next) {
		}
	}
}

int main(int argc, char **argv)
{
	size_t len;
	char *src;
	struct arena a;
	struct node *root;
	const char *path, *name = NULL, *o, *outpath = NULL;
	char mode;
	int iso = 0, i, vetted = 0;

	/* POSIX utility syntax, in ISO C (no getopt): options in any order and
	 * grouped (-sn NAME, -nNAME), -- ends them, one FILE operand */
	mode = 0; /* 0: compile to C */
	arena_init(&a);
	gx_root = find_root(&a, argv[0]);
	for (i = 1; i < argc && argv[i][0] == '-' && argv[i][1] != '\0'; i++) {
		if (strcmp(argv[i], "--") == 0) {
			i++;
			break;
		}
		for (o = argv[i] + 1; *o; o++) {
			if (*o == 's') {
				iso = 1;
			} else if (*o == 'T') {
				emit_tests = 1;
			} else if (*o == 'P') {
				emit_prov = 1;
			} else if (*o == 'V') {
				printf("gxc %s\n", GX_VERSION);
				return 0;
			} else if (*o == 'o') { /* the C into OUT, which its #line directives name */
				outpath = o[1] ? o + 1 : i + 1 < argc ? argv[++i] : NULL;
				if (!outpath)
					die("gxc: -o needs a file");
				break;
			} else if (*o == 'n') { /* read FILE, but as NAME (an editor's unsaved buffer) */
				name = o[1] ? o + 1 : i + 1 < argc ? argv[++i] : NULL;
				if (!name)
					die("gxc: -n needs a NAME");
				break;
			} else if (strchr("tpcfiauwvej", *o) && !mode) {
				mode = *o;
			} else {
				die("usage: gxc [-s] [-T] [-P] [-n NAME] [-o OUT] FILE  compile to C on stdout or OUT (line 1: the libraries to link,\n"
				    "                                          line 2: gx's version)\n"
				    "       gxc -V              print gxc's version\n"
				    "       gxc -t|-p|-c FILE   dump tokens | AST | typed AST\n"
				    "       gxc -f FILE         print FILE formatted (tools/gx fmt rewrites files)\n"
				    "       gxc -i FILE         print an index of FILE's declarations and names (JSON)\n"
				    "       gxc -a FILE         print where each function allocates in its caller's arena\n"
				    "       gxc -u FILE         list every crossing into C (the program's claims gxc can't check)\n"
				    "       gxc -w FILE         print whether each function may wait (let other tasks run), and why\n"
				    "       gxc -e FILE         print whether each function has effects (I/O, C, waits, writes), and why\n"
				    "       gxc -j FILE         list FILE's stores and how each was judged (testing the checker)\n"
				    "       gxc -v FILE         print style findings, FILE only (exit 1 if any)\n"
				    "  -s       strict ISO C: no POSIX feature macro\n"
				    "  -T       a test runner: main lists FILE's tests, or runs test N (gx test)\n"
				    "  -P       provenance checks: a store that outlives a pool panics (debugging)\n"
				    "  -n NAME  read FILE, but name it NAME (in errors, for imports)\n"
				    "  -o OUT   write the C to OUT (its #line directives name it, after C blocks)\n"
				    "FILE may be '-' for stdin; one mode at most");
			}
		}
	}
	if (argc - i != 1)
		die("gxc: expected one FILE (gxc -h for usage)");
	path = argv[i];
	src = read_file(path, &len);
	if (name)
		path = name;
	if (mode == 't') {
		dump_tokens(path, src);
	} else if (mode == 'f') {
		fmt_file(stdout, path, src);
	} else if (mode == 'v') {
		root = parse_file(&a, path, src);
		if (parse_errors())
			exit(1);
		vetted = vet_file(stdout, root) != 0;
	} else {
		root = parse_file(&a, path, src);
		load_imports(&a, root);
		if (parse_errors() && mode != 'i')
			exit(1);
		if (parse_errors())
			check_quiet = 1; /* the index of what parsed; type errors would mostly echo the syntax errors */
		if (mode == 'i') {
			check_lenient = 1;
			check_file(&a, path, root);
			index_file(stdout, root);
		} else if (mode == 'p') {
			ast_dump(stdout, root);
		} else {
			if (mode == 'j')
				store_list = path;
			check_file(&a, path, root);
			if (mode == 'j') {
				/* listed by the checker's report walk */
			} else if (mode == 'c') {
				ast_dump_typed(stdout, root);
			} else if (mode == 'a') {
				alloc_report(stdout, root);
			} else if (mode == 'u') {
				cbound_report(stdout, root);
			} else if (mode == 'w') {
				wait_report(stdout, root);
			} else if (mode == 'e') {
				effect_report(stdout, root);
			} else {
				FILE *t = tmpfile(), *out = stdout;
				char *self;

				if (!t)
					die("gxc: no temporary file");
				print_links(t, root);
				emit_file(&a, t, path, root, iso);
				if (outpath && !(out = fopen(outpath, "w")))
					die("gxc: cannot write %s", outpath);
				if (outpath) {
					self = (char *)outpath;
				} else { /* on stdout: FILE.c, as gx names the C it builds */
					self = arena_alloc(&a, strlen(path) + 3);
					strcpy(self, path);
					strcat(self, ".c");
				}
				copy_output(t, out, self);
				fclose(t);
				if (out != stdout && (fclose(out) == EOF))
					die("gxc: error writing %s", outpath);
			}
		}
	}
	arena_free(&a);
	if (fflush(stdout) == EOF || ferror(stdout))
		die("error writing stdout");
	return vetted;
}
