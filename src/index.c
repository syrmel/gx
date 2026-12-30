#include <ctype.h>
#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include "check.h"
#include "escape.h"
#include "index.h"

/* gxc -i: what an editor needs to know about the main file, as JSON:
 *
 * {"files": [path, ...],                     file indexes, 0 the main file
 *  "symbols": [{"name", "kind", "detail", "line", "col", "end",
 *               "children": [...]}, ...],    top-level declarations (outline);
 *                                            kind: an LSP SymbolKind number
 *  "refs": [{"line", "col", "len", "hover", "def": [file, line, col], "w", "p"}, ...],
 *                                            names used in the main file; "w": true
 *                                            on a variable that can be written through;
 *                                            "p": true on a pure function's name
 *  "scopes": [{"line", "end", "locals": [{"name", "type", "line"}]}],
 *                                            the main file's functions and the
 *                                            names declared in them (for completion)
 *  "types": {name: {"fields": [{"name", "type"}], "methods": [{"name", "detail"}],
 *                   "variants": [name]}},   every struct and enum, by display name
 *  "globals": [{"name", "kind", "detail"}],  the main file's top-level names,
 *  "modules": {name: [{"name", "kind", "detail"}]}, an imported module's,
 *  "cnames": [{"name", "kind", "detail"}]}   and the C names declared
 *
 * Lines and columns are 1-based, columns in bytes. Works on programs with
 * type errors (check_lenient): what failed to resolve is left out. */

enum { SK_MODULE = 2, SK_METHOD = 6, SK_FIELD = 8, SK_ENUM = 10, SK_INTERFACE = 11, SK_FUNCTION = 12, SK_VARIABLE = 13,
       SK_CONSTANT = 14, SK_ENUM_MEMBER = 22, SK_STRUCT = 23, SK_TYPE_PARAMETER = 26 };

static FILE *out;
static const struct node *root;
static int first_ref;

static void jstr(const char *s)
{
	fputc('"', out);
	for (; *s; s++) {
		unsigned char c = (unsigned char)*s;

		if (c == '"' || c == '\\')
			fprintf(out, "\\%c", c);
		else if (c == '\n')
			fputs("\\n", out);
		else if (c == '\t')
			fputs("\\t", out);
		else if (c < 0x20)
			fprintf(out, "\\u%04x", c);
		else
			fputc(c, out);
	}
	fputc('"', out);
}

/* a small string builder for hover texts and signatures */
struct sb { char buf[1024]; size_t n; };

static void sb_add(struct sb *b, const char *s)
{
	size_t k = strlen(s);

	if (b->n + k >= sizeof b->buf)
		k = sizeof b->buf - 1 - b->n;
	memcpy(b->buf + b->n, s, k);
	b->n += k;
	b->buf[b->n] = '\0';
}

static const char *tname(const struct type *t)
{
	return t ? t->name : "?";
}

static const struct node *checked(const struct node *n);

/* parameter i of fn (the receiver first), or NULL */
static const char *param_at(const struct node *fn, int i)
{
	const struct node *p;

	if (fn->fn.recv && i-- == 0)
		return fn->fn.recv->param.name;
	for (p = fn->fn.params; p && i > 0; p = p->next)
		i--;
	return p ? p->param.name : NULL;
}

/* parameter i's type in the checked fn, or NULL */
static const struct type *param_type(const struct node *fn, int i)
{
	const struct node *p, *typed = checked(fn);

	if (typed->fn.recv && i-- == 0)
		return typed->fn.recv->ty;
	for (p = typed->fn.params; p && i > 0; p = p->next)
		i--;
	return p ? p->ty : NULL;
}

/* the names of the parameters in mask, "a, b"; with ptrs, only pointers. How many. */
static int param_list(struct sb *b, const struct node *fn, uint64_t mask, int ptrs)
{
	const struct type *t;
	const char *name;
	int i, n = 0;

	for (i = 0; i < 63; i++)
		if ((mask >> i & 1) && (name = param_at(fn, i)) &&
		    (!ptrs || ((t = param_type(fn, i)) && (t->kind == TY_PTR || (t->kind == TY_OPTION && t->elem->kind == TY_PTR))))) {
			sb_add(b, n++ ? ", " : "");
			sb_add(b, name);
		}
	return n;
}

static int next_pure; /* the next ref is a pure function ("p": true) */

/* the condition for "// pure" in a hover */
static int pure_fn(const struct sym *y)
{
	return y->kind == SYM_FN && !check_errors() && y->decl->kind == N_FN && y->decl->fn.body && !y->decl->fn.generic &&
	       is_pure(y->decl);
}

/* What escape analysis found a function does with its parameters, which
 * decides what may be passed to it inside a pool or to a task:
 * "// stores s into b" lines after its signature. */
static void escapes(struct sb *b, const struct sym *y)
{
	const struct node *fn = y->decl;
	const char *name;
	size_t mark;
	int i;

	for (i = 0; i < 63; i++) {
		if (!(y->stores >> i & 1) || !(name = param_at(fn, i)))
			continue;
		if (y->ssrc && y->ssrc[i]) {
			sb_add(b, "\n// stores ");
			param_list(b, fn, y->ssrc[i], 0);
			sb_add(b, " into ");
			sb_add(b, name);
		}
		if (y->sfresh >> i & 1) {
			sb_add(b, "\n// stores data it makes into ");
			sb_add(b, name);
		}
	}
	if (pure_fn(y))
		sb_add(b, "\n// pure: no I/O, C, waits or writes a caller sees (gxc -e)");
	if (y->decl->fn.noalloc)
		sb_add(b, "\n// noalloc: allocates nothing in its caller's arena");
	else if (!y->asites && !check_errors() && y->decl->kind == N_FN && y->decl->fn.body)
		sb_add(b, "\n// allocates nothing in its caller's arena");
	else if (y->asites) { /* found by the escape report pass (a program that checks) */
		const struct asite *a;
		char what[96], line[32];
		int ok = 0, n = 0;

		for (a = y->asites; a; a = a->next, n++)
			ok |= !a->failing;
		esc_what(y->asites->at, what, sizeof what);
		snprintf(line, sizeof line, ", line %d", src_line(y->asites->at->line));
		sb_add(b, "\n// allocates in its caller's arena");
		sb_add(b, ok ? "" : " when it fails");
		sb_add(b, ": ");
		sb_add(b, what);
		sb_add(b, line);
		if (n > 1) {
			snprintf(line, sizeof line, " (and %d more: gxc -a)", n - 1);
			sb_add(b, line);
		}
	}
	mark = b->n;
	sb_add(b, "\n// keeps the pointer ");
	if (!param_list(b, fn, y->keeps, 1))
		b->buf[b->n = mark] = '\0';
	mark = b->n;
	sb_add(b, "\n// its result may point into ");
	if (!param_list(b, fn, y->rets, 1))
		b->buf[b->n = mark] = '\0';
}


/* The file src_path(i), read once ("" when it can't be) */
static const char *file_text(int i)
{
	static char *text[64];
	FILE *f;
	long n;

	if (i < 0 || i >= 64)
		return "";
	if (!text[i]) {
		text[i] = "";
		if ((f = fopen(src_path(i), "rb"))) {
			if (!fseek(f, 0, SEEK_END) && (n = ftell(f)) >= 0 && !fseek(f, 0, SEEK_SET)) {
				char *t = malloc((size_t)n + 1);

				if (t && fread(t, 1, (size_t)n, f) == (size_t)n) {
					t[n] = '\0';
					text[i] = t;
				} else
					free(t);
			}
			fclose(f);
		}
	}
	return text[i];
}

/* The first 3 lines of the // comment right above fn (no blank line between),
 * as written: what the function is about. */
static void doc_above(struct sb *b, const struct node *fn)
{
	const char *t = file_text(fn->line >> LINE_SHIFT), *ls[256], *p;
	int line = src_line(fn->line), n = 0, k, i;

	for (p = t, k = 1; *p && k < line && n < 256; k++) { /* the start of each line before fn's */
		ls[n++] = p;
		p = strchr(p, '\n');
		if (!p)
			return;
		p++;
	}
	if (k < line)
		return;
	for (i = n; i > 0; i--) { /* up to the first line of the comment */
		p = ls[i - 1];
		while (*p == ' ' || *p == '\t')
			p++;
		if (p[0] != '/' || p[1] != '/')
			break;
	}
	for (k = 0; i < n && k < 3; i++, k++) {
		size_t len;

		p = ls[i];
		while (*p == ' ' || *p == '\t')
			p++;
		p += 2;
		if (*p == ' ')
			p++;
		len = strcspn(p, "\r\n");
		sb_add(b, "\n// ");
		if (b->n + len >= sizeof b->buf)
			len = sizeof b->buf - 1 - b->n;
		memcpy(b->buf + b->n, p, len);
		b->n += len;
		b->buf[b->n] = '\0';
	}
}

static void type_name(struct sb *b, const struct type *t);

/* a parameter's marks, as written: keep, mut or into */
static void param_marks(struct sb *b, const struct node *p)
{
	if (p->param.is_keep)
		sb_add(b, "keep ");
	if (p->param.is_into)
		sb_add(b, "into ");
	else if (p->param.is_mut)
		sb_add(b, "mut ");
}

/* fn name(a T, b U) R, fn (r T) name(...) R, fn C.name(...) R; fn name[T: c](...) */
static void signature(struct sb *b, const struct node *fn)
{
	const struct node *p, *typed = checked(fn), *tp = typed->fn.params;

	sb_add(b, "fn ");
	if (fn->fn.recv) {
		sb_add(b, "(");
		param_marks(b, fn->fn.recv);
		sb_add(b, fn->fn.recv->param.name);
		sb_add(b, " ");
		type_name(b, typed->fn.recv->ty);
		sb_add(b, ") ");
	}
	if (fn->kind == N_CFN)
		sb_add(b, "C.");
	sb_add(b, fn->fn.name);
	if (fn->fn.tparams) {
		const struct node *tp;

		sb_add(b, "[");
		for (tp = fn->fn.tparams; tp; tp = tp->next) {
			sb_add(b, tp->param.name);
			if (tp->param.type) {
				sb_add(b, ": ");
				sb_add(b, tp->param.type->ident.name);
			}
			if (tp->next)
				sb_add(b, ", ");
		}
		sb_add(b, "]");
	}
	sb_add(b, "(");
	for (p = fn->fn.params; p; p = p->next, tp = tp ? tp->next : NULL) {
		if (p != fn->fn.params)
			sb_add(b, ", ");
		param_marks(b, p);
		sb_add(b, p->param.name);
		sb_add(b, " ");
		type_name(b, tp ? tp->ty : p->ty);
	}
	if (fn->fn.variadic)
		sb_add(b, fn->fn.params ? ", ..." : "...");
	sb_add(b, ")");
	if (typed->ty && typed->ty != &ty_void) {
		sb_add(b, " ");
		type_name(b, typed->ty);
	}
}

static void signature(struct sb *b, const struct node *fn);

/* struct S { f T ... } / enum E { V ... } / interface I { fn m() ... } as declared */
static void type_decl(struct sb *b, const struct node *d)
{
	const struct node *f;

	if (d->kind == N_IFACE) {
		sb_add(b, "interface ");
		sb_add(b, d->enum_.name);
		sb_add(b, " {");
		for (f = d->enum_.variants; f; f = f->next) {
			sb_add(b, "\n\t");
			signature(b, f);
		}
		sb_add(b, "\n}");
		return;
	}
	if (d->kind == N_ENUM) {
		sb_add(b, "enum ");
		sb_add(b, d->enum_.name);
		sb_add(b, " {");
		for (f = d->enum_.variants; f; f = f->next) {
			sb_add(b, "\n\t");
			sb_add(b, f->struct_.name);
		}
		sb_add(b, "\n}");
		return;
	}
	sb_add(b, d->struct_.c == 2 ? "type C." : d->struct_.c ? "struct C." : "struct ");
	if (d->struct_.tparams && d->ty) {
		sb_add(b, d->ty->name); /* Name[T, U] */
	} else {
		sb_add(b, d->struct_.name);
	}
	sb_add(b, d->struct_.c == 2 ? " struct {" : " {");
	{
		const struct field *tf = d->ty ? d->ty->fields : NULL;

		for (f = d->struct_.fields; f; f = f->next, tf = tf ? tf->next : NULL) {
			sb_add(b, "\n\t");
			sb_add(b, f->param.name);
			sb_add(b, " ");
			sb_add(b, tname(f->ty ? f->ty : tf ? tf->type : NULL));
		}
	}
	sb_add(b, f == d->struct_.fields ? "}" : "\n}");
}

static int max_line(const struct node *n);

/* A generic template's once-checked copy (typed with its parameters), or n. */
static const struct node *checked(const struct node *n)
{
	const struct node *g;

	if (n->kind != N_FN || !n->fn.generic)
		return n;
	for (g = check_generic_bodies(); g; g = g->next)
		if (g->line == n->line && g->col == n->col)
			return g;
	return n;
}

/* Functions the tools look into: not templates (their checked copies stand
 * in) and not instances (the generic view is the one written). */
static int skipped(const struct node *n)
{
	return (n->kind == N_FN || n->kind == N_CFN) && n->fn.inst;
}

static void ref_len(int line, int col, size_t len, const char *hover, const struct node *def, int w)
{
	if (line >> LINE_SHIFT) /* only the main file's names */
		return;
	fprintf(out, "%s\n {\"line\": %d, \"col\": %d, \"len\": %u, \"hover\": ", first_ref ? "" : ",", line, col,
	        (unsigned)len);
	jstr(hover);
	if (def)
		fprintf(out, ", \"def\": [%d, %d, %d]", def->line >> LINE_SHIFT, src_line(def->line), def->col);
	if (w)
		fputs(", \"w\": true", out);
	if (next_pure)
		fputs(", \"p\": true", out);
	next_pure = 0;
	fputc('}', out);
	first_ref = 0;
}

static void ref(int line, int col, const char *name, const char *hover, const struct node *def)
{
	ref_len(line, col, strlen(name), hover, def, 0);
}

/* a reference: what is written through it is shared (pointer, slice, list, map) */
static int is_view(const struct type *t)
{
	return t && (t->kind == TY_PTR || t->kind == TY_SLICE || t->kind == TY_MAP);
}

/* a parameter of a copied type without mut: the function's own copy */
static int scratch(const struct sym *y)
{
	return y->decl && y->decl->kind == N_PARAM && y->decl->param.scratch && !y->decl->param.is_mut;
}

/* Can a write go through variable y? mut, or a second name of a writable
 * view (SPEC 4: ys := xs of a mut xs); a parameter only if mut. */
static int writable(const struct sym *y)
{
	if (scratch(y)) /* a copy of a value: its own, no write reaches a caller */
		return 0;
	if (y->is_mut)
		return 1;
	if (y->ro || (y->decl && y->decl->kind == N_PARAM))
		return 0;
	return is_view(y->type) && !y->type->ro;
}

/* t's name as written: read-only is a view a name has, not part of a type
 * (SPEC 9.9), so its "read-only " is left out (the hover says it after) */
static void type_name(struct sb *b, const struct type *t)
{
	const char *s = tname(t), *k;
	char buf[2];

	buf[1] = '\0';
	while ((k = strstr(s, "read-only ")) && (k == s || !(isalnum((unsigned char)k[-1]) || k[-1] == '_'))) {
		for (; s < k; s++) {
			buf[0] = *s;
			sb_add(b, buf);
		}
		s = k + strlen("read-only ");
	}
	sb_add(b, s);
}

/* after a variable's type: whether a view can be written through it, where
 * mut doesn't say so */
static void access(struct sb *b, const struct sym *y, const struct type *t)
{
	if (!y->is_mut && (is_view(t) || y->ro))
		sb_add(b, writable(y) ? " (writable)" : " (read-only)");
}

/* the declaration of struct/enum type t (G or C), or NULL */
static const struct node *decl_of(const struct type *t)
{
	const struct node *n;

	for (n = root->root.items; t && n; n = n->next)
		if ((n->kind == N_STRUCT || n->kind == N_ENUM || n->kind == N_IFACE) && n->ty &&
		    (n->ty == t || (t->gen && n->ty->gen == t->gen))) /* an instance: its template */
			return n;
	return NULL;
}

static const struct node *field_decl(const struct type *t, const char *name)
{
	const struct node *d, *f;

	if (t && t->kind == TY_PTR)
		t = t->elem;
	if (t && t->kind == TY_OPTION && t->elem->kind == TY_PTR)
		t = t->elem->elem;
	d = decl_of(t);
	if (!d || d->kind != N_STRUCT)
		return NULL;
	for (f = d->struct_.fields; f; f = f->next)
		if (strcmp(f->param.name, name) == 0)
			return f;
	return NULL;
}

/* a name used as a type: T or m.T */
static const struct node *type_named(const struct node *tn)
{
	const struct node *n;
	int mod = tn->line >> LINE_SHIFT;

	if (tn->ident.mod) {
		mod = -1;
		for (n = root->root.items; n; n = n->next)
			if (n->kind == N_IMPORT && (n->line >> LINE_SHIFT) == (tn->line >> LINE_SHIFT) && n->raw.name &&
			    strcmp(n->raw.name, tn->ident.mod) == 0)
				mod = n->aux;
		if (mod < 0)
			return NULL;
	}
	for (n = root->root.items; n; n = n->next)
		if ((n->line >> LINE_SHIFT) == mod &&
		    ((n->kind == N_STRUCT && !n->struct_.c && strcmp(n->struct_.name, tn->ident.name) == 0) ||
		     ((n->kind == N_ENUM || n->kind == N_IFACE) && strcmp(n->enum_.name, tn->ident.name) == 0)))
			return n;
	return NULL;
}

/* Does a t read through a read-only pointer, unchanged, deserve saying so?
 * Its type doesn't show it (a map, a [][]U, a struct holding a slice: read
 * in place); numbers and strings can't be written anyway. */
static int ro_note(const struct type *t)
{
	switch (t->kind) {
	case TY_VOID: case TY_INT: case TY_FLOAT: case TY_BOOL: case TY_STRING: case TY_DEC: case TY_ID:
	case TY_CNAME: case TY_PARAM:
		return 0;
	case TY_PTR: case TY_SLICE:
		return !t->ro;
	case TY_OPTION: /* ?const &T says it */
		return ro_note(t->elem);
	default:
		return 1;
	}
}

/* what the const place n is read through: a const pointer's type, or a
 * binding made in place ('x') */
static const char *ro_through(const struct node *n)
{
	static char buf[128];

	for (;;) {
		const struct node *b = n->kind == N_FIELD ? n->field.base : n->kind == N_INDEX ? n->index.base :
		                       n->kind == N_SLICE ? n->slice.base :
		                       n->kind == N_UNARY ? n->unary.operand : NULL;

		if (n->kind == N_IDENT && n->sym && n->sym->ro) {
			snprintf(buf, sizeof buf, "'%s'", n->ident.name);
			return buf;
		}
		if (!b || !b->ty)
			return "a read-only pointer";
		if ((b->ty->kind == TY_PTR || b->ty->kind == TY_SLICE) && b->ty->ro) /* (its "read-only ") */
			return b->ty->name + (strncmp(b->ty->name, "read-only ", 10) == 0 ? 10 : 0);
		n = b;
	}
}

static void sym_ref(int line, int col, const char *name, const struct sym *y)
{
	struct sb b = { "", 0 };

	if (!y || !y->decl)
		return;
	switch (y->kind) {
	case SYM_VAR:
		if (scratch(y))
			sb_add(&b, "scratch ");
		else if (y->is_mut)
			sb_add(&b, "mut ");
		sb_add(&b, name);
		sb_add(&b, " ");
		type_name(&b, y->type);
		access(&b, y, y->type);
		ref_len(line, col, strlen(name), b.buf, y->decl, writable(y));
		return;
	case SYM_FN:
		signature(&b, y->decl);
		doc_above(&b, y->decl);
		escapes(&b, y);
		next_pure = pure_fn(y);
		break;
	case SYM_CFN:
		signature(&b, y->decl);
		doc_above(&b, y->decl);
		break;
	case SYM_CCONST:
		sb_add(&b, "const C.");
		sb_add(&b, name);
		sb_add(&b, " ");
		sb_add(&b, tname(y->type));
		break;
	case SYM_TYPE:
		if (y->decl->kind == N_STRUCT || y->decl->kind == N_ENUM)
			type_decl(&b, y->decl);
		else
			sb_add(&b, name);
		break;
	default:
		return;
	}
	ref(line, col, name, b.buf, y->decl);
}

static void walk(const struct node *n);
static int in_params; /* walking a function's parameters */

static void walk_list(const struct node *n)
{
	for (; n; n = n->next)
		walk(n);
}

/* An empty hover text. One for the whole walk, not a buffer per level: the
 * walk recurses as deep as the tree (up to gxc's limit, 256 levels), and each
 * text is printed by ref() before walk goes deeper. */
static struct sb *hover_sb(void)
{
	static struct sb b;

	b.n = 0;
	b.buf[0] = '\0';
	return &b;
}

static void walk(const struct node *n)
{
	const struct node *d;
	struct sb *b;

	if (!n)
		return;
	switch (n->kind) {
	case N_FN:
	case N_CFN:
		if (skipped(n))
			break;
		if (n->sym && n->fn.nline && !n->fn.lit && !n->fn.test && (n->sym->kind == SYM_FN || n->sym->kind == SYM_CFN)) {
			struct sym *y = n->sym;
			struct sb *h = hover_sb();

			signature(h, n);
			doc_above(h, n);
			if (y->kind == SYM_FN)
				escapes(h, y);
			next_pure = pure_fn(y);
			ref_len(n->fn.nline, n->fn.ncol, strlen(n->fn.name), h->buf, NULL, 0);
		}
		if (n->fn.generic) {
			if ((d = checked(n)) != n)
				walk(d);
			break;
		}
		in_params = 1; /* a function's own: their mut, read-only (not a struct's fields) */
		if (n->fn.recv)
			walk(n->fn.recv);
		walk_list(n->fn.params);
		in_params = 0;
		walk(n->fn.ret);
		walk(n->fn.body);
		break;
	case N_PARAM:
		if (n->ty) {
			b = hover_sb();
			if (n->param.is_mut)
				sb_add(b, "mut ");
			sb_add(b, n->param.name);
			sb_add(b, " ");
			type_name(b, n->ty);
			if (in_params && !n->param.is_mut && is_view(n->ty))
				sb_add(b, " (read-only)");
			ref_len(n->line, n->col, strlen(n->param.name), b->buf, n, in_params && n->param.is_mut);
		}
		walk(n->param.type);
		break;
	case N_STRUCT:
		walk_list(n->struct_.fields);
		break;
	case N_ENUM:
		for (d = n->enum_.variants; d; d = d->next)
			walk_list(d->struct_.fields);
		break;
	case N_CONST:
		walk(n->cst.type);
		walk(n->cst.value);
		break;
	case N_CCONST:
	case N_CTYPE:
		walk(n->param.type);
		break;
	case N_TNAME:
		if ((d = type_named(n))) { /* T, or m.T: the whole name */
			b = hover_sb();
			type_decl(b, d);
			ref_len(n->line, n->col, strlen(n->ident.name) + (n->ident.mod ? strlen(n->ident.mod) + 1 : 0), b->buf, d, 0);
		}
		break;
	case N_TPTR: case N_TSLICE: case N_TOPT: case N_TRES: case N_TCHAN:
		walk(n->type.elem);
		break;
	case N_TMAP:
		walk(n->type.key);
		walk(n->type.elem);
		break;
	case N_TFN:
		walk_list(n->fn.params);
		walk(n->fn.ret);
		break;
	case N_BLOCK:
		walk_list(n->block.stmts);
		break;
	case N_LET:
		if (n->sym)
			sym_ref(n->line, n->let.name_col ? n->let.name_col : n->col, n->let.name, n->sym); /* (mut x: at x) */
		walk(n->let.value);
		break;
	case N_ASSIGN:
	case N_BINARY:
		walk(n->bin.lhs);
		walk(n->bin.rhs);
		break;
	case N_INCDEC: case N_UNARY: case N_PROP: case N_WRAP: case N_PCAST:
		walk(n->unary.operand);
		break;
	case N_IF:
	case N_COND:
		walk(n->if_.bind); /* if v := opt: v's declaration */
		walk(n->if_.cond);
		walk(n->if_.then);
		walk(n->if_.els);
		break;
	case N_FOR:
		walk(n->for_.cond);
		walk(n->for_.lo);
		walk(n->for_.hi);
		walk(n->for_.coll);
		walk(n->for_.body);
		break;
	case N_RETURN:
		walk(n->return_.value);
		break;
	case N_DEFER:
	case N_SPAWN:
		walk(n->defer_.body);
		break;
	case N_POOL:
	case N_GROUP:
		walk(n->pool_.body);
		break;
	case N_MATCH:
	case N_SELECT:
		walk(n->match.expr);
		walk_list(n->match.arms);
		break;
	case N_ARM:
		if (!n->arm.pats || n->arm.pats->kind != N_LET) /* a select's v := ch.recv() opens its body */
			walk_list(n->arm.pats);
		walk(n->arm.body);
		break;
	case N_IDENT:
		if (n->sym)
			sym_ref(n->line, n->col, n->ident.name, n->sym);
		break;
	case N_CALL:
		walk(n->call.callee);
		walk_list(n->call.args);
		break;
	case N_INDEX:
		walk(n->index.base);
		walk(n->index.index);
		break;
	case N_SLICE:
		walk(n->slice.base);
		walk(n->slice.lo);
		walk(n->slice.hi);
		break;
	case N_FIELD:
		walk(n->field.base);
		if (n->field.base->ty && (n->field.base->ty->kind == TY_IFACE ||
		                          (n->field.base->ty->kind == TY_OPTION && n->field.base->ty->elem->kind == TY_IFACE))) {
			const struct type *it = n->field.base->ty->kind == TY_IFACE ? n->field.base->ty : n->field.base->ty->elem;

			if ((d = decl_of(it)))
				for (d = d->enum_.variants; d && strcmp(d->fn.name, n->field.name) != 0; d = d->next) {
				}
			if (d) { /* a method of an interface: as it declares it */
				b = hover_sb();
				signature(b, d);
				ref(n->field.nline, n->field.ncol, n->field.name, b->buf, d);
			}
		} else if (n->sym && n->sym->kind != SYM_VAR) { /* C.name, m.name, a method */
			sym_ref(n->field.nline, n->field.ncol, n->field.name, n->sym);
		} else if (n->field.base->ty && (d = field_decl(n->field.base->ty, n->field.name))) {
			b = hover_sb();
			sb_add(b, n->field.name);
			sb_add(b, " ");
			type_name(b, n->ty);
			if (n->roplace && n->ty && ro_note(n->ty)) {
				sb_add(b, " (read-only: through ");
				sb_add(b, ro_through(n));
				sb_add(b, ")");
			}
			ref(n->field.nline, n->field.ncol, n->field.name, b->buf, d);
		}
		break;
	case N_INTERP:
		walk_list(n->interp.parts);
		break;
	case N_FMT:
		walk(n->fmt.expr);
		break;
	case N_OR:
		walk(n->or_.expr);
		walk(n->or_.block);
		break;
	case N_SLIT:
		if ((d = decl_of(n->ty)) && !n->slit.variant) {
			b = hover_sb();
			type_decl(b, d);
			ref(n->line, n->col, n->slit.name, b->buf, d);
		}
		for (d = n->slit.inits; d; d = d->next) {
			const struct node *f = field_decl(n->ty, d->finit.name);

			if (f) {
				b = hover_sb();
				sb_add(b, f->param.name);
				sb_add(b, " ");
				sb_add(b, tname(f->ty));
				ref(d->line, d->col, d->finit.name, b->buf, f);
			}
			walk(d->finit.value);
		}
		break;
	case N_ALIT:
		walk(n->alit.type);
		walk_list(n->alit.elems);
		break;
	case N_MLIT:
		walk(n->mlit.type);
		walk_list(n->mlit.keys);
		walk_list(n->mlit.vals);
		break;
	default:
		break;
	}
}

static int max_line_list(const struct node *n)
{
	int m = 0, k;

	for (; n; n = n->next)
		if ((k = max_line(n)) > m)
			m = k;
	return m;
}

/* the last line a declaration spans (its last statement, closing brace aside) */
static int max_line(const struct node *n)
{
	int m = n ? src_line(n->line) : 0, k;

	if (!n)
		return 0;
	switch (n->kind) {
	case N_FN: case N_CFN: k = max_line(n->fn.body); break;
	case N_BLOCK: k = max_line_list(n->block.stmts); break;
	case N_STRUCT: k = max_line_list(n->struct_.fields); break;
	case N_ENUM: k = max_line_list(n->enum_.variants); break;
	case N_IF: k = n->if_.els ? max_line(n->if_.els) : max_line(n->if_.then); break;
	case N_FOR: k = max_line(n->for_.body); break;
	case N_POOL: case N_GROUP: k = max_line(n->pool_.body); break;
	case N_DEFER: case N_SPAWN: k = max_line(n->defer_.body); break;
	case N_MATCH: case N_SELECT: k = max_line_list(n->match.arms); break;
	case N_ARM: k = max_line(n->arm.body); break;
	case N_LET: k = max_line(n->let.value); break;
	case N_OR: k = max_line(n->or_.block); break;
	case N_CALL: k = max_line_list(n->call.args); break;
	default: k = 0; break;
	}
	return k > m ? k : m;
}

static void symbol(const char *name, int kind, const char *detail, const struct node *at, int end)
{
	fprintf(out, "{\"name\": ");
	jstr(name);
	fprintf(out, ", \"kind\": %d, \"detail\": ", kind);
	jstr(detail);
	fprintf(out, ", \"line\": %d, \"col\": %d, \"end\": %d", src_line(at->line), at->col, end + 1);
}

static void symbols(void)
{
	const struct node *n, *f;
	int first = 1;

	fputs("\"symbols\": [", out);
	for (n = root->root.items; n; n = n->next) {
		struct sb b = { "", 0 }, name = { "", 0 };
		int end = max_line(n);

		if ((n->line >> LINE_SHIFT) || n->kind == N_INCLUDE || n->kind == N_LINK || n->kind == N_SETTING || n->kind == N_CBLOCK ||
		    (n->kind == N_FN && n->fn.lit)) /* a function literal is part of the function it is in */
			continue;
		if (!first)
			fputc(',', out);
		first = 0;
		fputs("\n ", out);
		switch (n->kind) {
		case N_FN:
		case N_CFN:
			signature(&b, n);
			if (n->fn.recv) {
				const struct type *rt = checked(n)->fn.recv->ty;

				sb_add(&name, tname(rt && rt->kind == TY_PTR ? rt->elem : rt));
				sb_add(&name, ".");
			} else if (n->kind == N_CFN) {
				sb_add(&name, "C.");
			}
			sb_add(&name, n->fn.name);
			symbol(name.buf, n->fn.recv ? SK_METHOD : SK_FUNCTION, b.buf, n, end);
			break;
		case N_IFACE:
			type_decl(&b, n);
			symbol(n->enum_.name, SK_INTERFACE, b.buf, n, end);
			fputs(", \"children\": [", out);
			for (f = n->enum_.variants; f; f = f->next) {
				struct sb fb = { "", 0 };

				signature(&fb, f);
				symbol(f->fn.name, SK_METHOD, fb.buf, f, src_line(f->line));
				fputs(f->next ? "}, " : "}", out);
			}
			fputc(']', out);
			break;
		case N_STRUCT:
		case N_ENUM:
			type_decl(&b, n);
			if (n->kind == N_STRUCT && n->struct_.c)
				sb_add(&name, "C.");
			sb_add(&name, n->kind == N_ENUM ? n->enum_.name : n->struct_.name);
			symbol(name.buf, n->kind == N_ENUM ? SK_ENUM : SK_STRUCT, b.buf, n, end);
			fputs(", \"children\": [", out);
			for (f = n->kind == N_ENUM ? n->enum_.variants : n->struct_.fields; f; f = f->next) {
				struct sb fb = { "", 0 };

				if (n->kind == N_STRUCT) {
					sb_add(&fb, tname(f->ty));
					symbol(f->param.name, SK_FIELD, fb.buf, f, src_line(f->line));
				} else {
					symbol(f->struct_.name, SK_ENUM_MEMBER, "", f, src_line(f->line));
				}
				fputs(f->next ? "}, " : "}", out);
			}
			fputc(']', out);
			break;
		case N_CONST:
			sb_add(&b, tname(n->ty));
			symbol(n->cst.name, SK_CONSTANT, n->ty ? b.buf : "", n, end);
			break;
		case N_CCONST:
			sb_add(&name, "C.");
			sb_add(&name, n->param.name);
			symbol(name.buf, SK_CONSTANT, tname(n->ty), n, end);
			break;
		case N_CTYPE:
			sb_add(&name, "C.");
			sb_add(&name, n->param.name);
			symbol(name.buf, SK_TYPE_PARAMETER, n->ty && n->ty->sig ? n->ty->sig->name : "", n, end);
			break;
		case N_IMPORT:
			symbol(n->raw.text, SK_MODULE, "", n, end);
			break;
		default: /* not reached: the kinds above are all a file's declarations */
			symbol("?", SK_VARIABLE, "", n, end);
			break;
		}
		fputc('}', out);
	}
	fputs("]", out);
}

/* ---- completion data ---- */

enum { CK_METHOD = 2, CK_FUNCTION = 3, CK_FIELD = 5, CK_VARIABLE = 6, CK_INTERFACE = 8, CK_MODULE = 9, CK_ENUM = 13,
       CK_ENUM_MEMBER = 20, CK_CONSTANT = 21, CK_STRUCT = 22 };

static int first_item;

static void item(const char *name, int kind, const char *detail)
{
	fputs(first_item ? "\n  {\"name\": " : ",\n  {\"name\": ", out);
	jstr(name);
	fprintf(out, ", \"kind\": %d, \"detail\": ", kind);
	jstr(detail);
	fputc('}', out);
	first_item = 0;
}

static void local(const char *name, const struct type *t, const struct node *at)
{
	if (!t || (at->line >> LINE_SHIFT))
		return;
	fputs(first_item ? "\n  {\"name\": " : ",\n  {\"name\": ", out);
	jstr(name);
	fputs(", \"type\": ", out);
	jstr(t->name);
	fprintf(out, ", \"line\": %d}", src_line(at->line));
	first_item = 0;
}

static void locals(const struct node *n);

static void locals_list(const struct node *n)
{
	for (; n; n = n->next)
		locals(n);
}

/* the names a function body declares, wherever they are */
static void locals(const struct node *n)
{
	if (!n)
		return;
	switch (n->kind) {
	case N_LET:
		local(n->let.name, n->ty ? n->ty : n->sym ? n->sym->type : NULL, n);
		locals(n->let.value);
		break;
	case N_FOR:
		if (n->sym)
			local(n->for_.var, n->sym->type, n);
		if (n->for_.idx && n->for_.coll && n->for_.coll->ty)
			local(n->for_.idx, n->for_.coll->ty->kind == TY_MAP ? n->for_.coll->ty->key : &ty_int, n);
		locals(n->for_.body);
		break;
	case N_OR:
		if (n->or_.expr->ty && n->or_.expr->ty->kind == TY_RESULT)
			local(n->or_.name ? n->or_.name : "err", type_error_value(NULL), n);
		locals(n->or_.expr);
		locals(n->or_.block);
		break;
	case N_BLOCK:
		locals_list(n->block.stmts);
		break;
	case N_IF:
		locals(n->if_.then);
		locals(n->if_.els);
		break;
	case N_POOL:
	case N_GROUP:
		locals(n->pool_.body);
		break;
	case N_DEFER:
	case N_SPAWN:
		locals(n->defer_.body);
		break;
	case N_MATCH:
	case N_SELECT:
		locals_list(n->match.arms);
		break;
	case N_ARM:
		locals(n->arm.body);
		break;
	case N_CALL:
		locals_list(n->call.args);
		break;
	default:
		break;
	}
}

static void scopes(void)
{
	const struct node *n, *f, *p;
	int first = 1;

	fputs("\"scopes\": [", out);
	for (n = root->root.items; n; n = n->next) {
		if ((n->kind != N_FN && n->kind != N_CFN) || !n->fn.body || (n->line >> LINE_SHIFT) || skipped(n))
			continue;
		f = checked(n); /* a template's typed copy */
		fprintf(out, "%s\n {\"line\": %d, \"end\": %d, \"locals\": [", first ? "" : ",", src_line(n->line),
		        max_line(n) + 1);
		first = 0;
		first_item = 1;
		if (f->fn.recv)
			local(f->fn.recv->param.name, f->fn.recv->ty, f);
		for (p = f->fn.params; p; p = p->next)
			local(p->param.name, p->ty, f);
		locals(f->fn.body);
		fputs("]}", out);
	}
	fputs("]", out);
}

static void methods_of(const struct type *t, const struct node *list)
{
	const struct node *m;

	for (m = list; m; m = m->next)
		if (m->kind == N_FN && m->fn.recv && m->fn.recv->ty) {
			const struct type *rt = m->fn.recv->ty;
			struct sb b = { "", 0 };

			if ((rt->kind == TY_PTR ? rt->elem : rt) != t)
				continue;
			if (!m->pub && m->line >> LINE_SHIFT) /* another module's private method */
				continue;
			signature(&b, m);
			item(m->fn.name, CK_METHOD, b.buf);
		}
}

static void type_entry(const struct type *t, int *first)
{
	const struct field *f;

	fprintf(out, "%s\n ", *first ? "" : ",");
	*first = 0;
	jstr(t->name);
	fputs(": {\"fields\": [", out);
	first_item = 1;
	if (t->kind == TY_STRUCT)
		for (f = t->fields; f; f = f->next)
			item(f->name, CK_FIELD, tname(f->type));
	fputs("], \"variants\": [", out);
	first_item = 1;
	if (t->kind == TY_ENUM)
		for (f = t->fields; f; f = f->next)
			item(f->name, CK_ENUM_MEMBER, "");
	fputs("], \"methods\": [", out);
	first_item = 1;
	if (t->kind == TY_IFACE) {
		const struct node *d = decl_of(t), *m;

		for (m = d ? d->enum_.variants : NULL; m; m = m->next) {
			struct sb b = { "", 0 };

			signature(&b, m);
			item(m->fn.name, CK_METHOD, b.buf);
		}
	}
	methods_of(t, root->root.items);
	methods_of(t, check_generic_bodies());
	fputs("]}", out);
}

/* every struct and enum of the program, with its members: as declared
 * (generic ones over their parameters), and each instance of a generic */
static void types(void)
{
	const struct node *n;
	const struct type *t;
	int first = 1;

	fputs("\"types\": {", out);
	for (n = root->root.items; n; n = n->next)
		if ((n->kind == N_STRUCT || n->kind == N_ENUM || n->kind == N_IFACE) && n->ty &&
		    (n->kind != N_STRUCT || !n->struct_.c))
			type_entry(n->ty, &first);
	for (n = root->root.items; n; n = n->next)
		if (n->kind == N_STRUCT && n->struct_.c && n->ty)
			type_entry(n->ty, &first);
	for (t = type_struct_first(); t; t = t->snext)
		if (t->gen)
			type_entry(t, &first);
	fputs("}", out);
}

/* the top-level names of module k */
static void module_items(int k)
{
	const struct node *n;

	first_item = 1;
	for (n = root->root.items; n; n = n->next) {
		struct sb b = { "", 0 };

		if ((n->line >> LINE_SHIFT) != k)
			continue;
		if (k && !n->pub) /* an imported module shows what it makes pub */
			continue;
		if (n->kind == N_FN && !n->fn.recv && !n->fn.lit) {
			signature(&b, n);
			item(n->fn.name, CK_FUNCTION, b.buf);
		} else if (n->kind == N_STRUCT && !n->struct_.c) {
			item(n->struct_.name, CK_STRUCT, "struct");
		} else if (n->kind == N_ENUM) {
			item(n->enum_.name, CK_ENUM, "enum");
		} else if (n->kind == N_IFACE) {
			item(n->enum_.name, CK_INTERFACE, "interface");
		} else if (n->kind == N_CONST) {
			item(n->cst.name, CK_CONSTANT, n->ty ? n->ty->name : "const");
		} else if (n->kind == N_IMPORT && k == 0) {
			const char *nm = n->raw.name, *sl, *dot;
			char buf[256];

			if (!nm) { /* the file's base name */
				sl = strrchr(n->raw.text, '/');
				sl = sl ? sl + 1 : n->raw.text;
				dot = strrchr(sl, '.');
				snprintf(buf, sizeof buf, "%.*s", (int)(dot ? (size_t)(dot - sl) : strlen(sl)), sl);
				nm = buf;
			}
			item(nm, CK_MODULE, n->raw.text);
		}
	}
}

static void globals(void)
{
	const struct node *n;
	int first = 1;

	fputs("\"globals\": [", out);
	module_items(0);
	fputs("],\n\"modules\": {", out);
	for (n = root->root.items; n; n = n->next) {
		const char *nm = n->raw.name, *sl, *dot;
		char buf[256];

		if (n->kind != N_IMPORT || (n->line >> LINE_SHIFT))
			continue;
		if (!nm) {
			sl = strrchr(n->raw.text, '/');
			sl = sl ? sl + 1 : n->raw.text;
			dot = strrchr(sl, '.');
			snprintf(buf, sizeof buf, "%.*s", (int)(dot ? (size_t)(dot - sl) : strlen(sl)), sl);
			nm = buf;
		}
		fprintf(out, "%s\n ", first ? "" : ",");
		first = 0;
		jstr(nm);
		fputs(": [", out);
		module_items(n->aux);
		fputs("]", out);
	}
	fputs("},\n\"cnames\": [", out);
	first_item = 1;
	for (n = root->root.items; n; n = n->next) {
		struct sb b = { "", 0 };

		if (n->kind == N_CFN) {
			signature(&b, n);
			item(n->fn.name, CK_FUNCTION, b.buf);
		} else if (n->kind == N_CCONST) {
			item(n->param.name, CK_CONSTANT, tname(n->ty));
		}
	}
	fputs("]", out);
}

void index_file(FILE *o, const struct node *program)
{
	int i;

	out = o;
	root = program;
	fputs("{\"files\": [", out);
	for (i = 0; i < src_count(); i++) {
		if (i)
			fputs(", ", out);
		jstr(src_path(i));
	}
	fputs("],\n", out);
	symbols();
	fputs(",\n\"refs\": [", out);
	first_ref = 1;
	walk_list(root->root.items);
	fputs("],\n", out);
	scopes();
	fputs(",\n", out);
	types();
	fputs(",\n", out);
	globals();
	fputs("}\n", out);
}
