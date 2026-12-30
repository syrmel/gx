#include <stdarg.h>
#include <string.h>
#include "vet.h"

/* gxc -v: the idioms the language has gained, looked for in the parsed
 * program (no types: every rule is a shape of the tree, and a shape the
 * advice surely fits). Each rule is one function below, named for the
 * feature that made the old shape unneeded; a finding is a line the author
 * either rewrites or, where the old shape is right, leaves, and the count
 * of what is left is held by tests/vet.sh against tests/vet.floor.
 *
 *   value-if     every branch of an if/else only assigns one place, or only
 *                returns: the if is an expression (`x = if c { a } else { b }`)
 *   value-match  the same for the arms of a match
 *   chain        an if / else if chain of == against constants on one value
 *                (three and an else, or four): a match
 *   bind         `if x != none` whose body unwraps x with `or` or `?`:
 *                `if v := x { }` gives the value, narrowed
 *   guard        `if x == none { return }` and an unwrap of x later in the
 *                block: `v := x or { return }` says it once
 *   get          `if m.has(k)` whose body reads m[k]: `if v := m.get(k) { }`
 */

struct vet {
	FILE *out;
	int hits;
};

static void hit(struct vet *v, const struct node *at, const char *rule, const char *fmt, ...)
{
	va_list ap;

	fprintf(v->out, "%s:%d:%d: vet %s: ", src_name(at->line), src_line(at->line), at->col, rule);
	va_start(ap, fmt);
	vfprintf(v->out, fmt, ap);
	va_end(ap);
	fputc('\n', v->out);
	v->hits++;
}

/* the places a rule compares: names, fields, indexes, constants, nothing
 * that calls or changes anything; same(a, b) is a == b for those, 0 for
 * anything else (so same(n, n) says whether n is one) */
static int same(const struct node *a, const struct node *b)
{
	if (a->kind != b->kind)
		return 0;
	switch (a->kind) {
	case N_IDENT:
		return !a->ident.targs && !b->ident.targs && strcmp(a->ident.name, b->ident.name) == 0 &&
		       (a->ident.mod == b->ident.mod ||
		        (a->ident.mod && b->ident.mod && strcmp(a->ident.mod, b->ident.mod) == 0));
	case N_FIELD:
		return !a->field.targs && !b->field.targs && strcmp(a->field.name, b->field.name) == 0 &&
		       same(a->field.base, b->field.base);
	case N_INDEX:
		/* c[] has no index (a cell's value): equal only to another c[] */
		return same(a->index.base, b->index.base) &&
		       (a->index.index && b->index.index ? same(a->index.index, b->index.index)
		                                         : a->index.index == b->index.index);
	case N_INT: case N_STR: case N_CHAR:
		return strcmp(a->raw.text, b->raw.text) == 0;
	default:
		return 0;
	}
}

static int pure(const struct node *n)
{
	return same(n, n);
}

/* e as source, for the advice (what pure() accepts) */
static void show(char *buf, size_t cap, const struct node *e)
{
	size_t n = strlen(buf);

	if (n + 1 >= cap)
		return;
	switch (e->kind) {
	case N_IDENT:
		snprintf(buf + n, cap - n, "%s%s%s", e->ident.mod ? e->ident.mod : "", e->ident.mod ? "." : "",
		         e->ident.name);
		break;
	case N_FIELD:
		show(buf, cap, e->field.base);
		n = strlen(buf);
		if (n + 1 < cap)
			snprintf(buf + n, cap - n, ".%s", e->field.name);
		break;
	case N_INDEX:
		show(buf, cap, e->index.base);
		n = strlen(buf);
		if (n + 1 < cap)
			snprintf(buf + n, cap - n, "[");
		show(buf, cap, e->index.index);
		n = strlen(buf);
		if (n + 1 < cap)
			snprintf(buf + n, cap - n, "]");
		break;
	case N_STR:
		snprintf(buf + n, cap - n, "\"%s\"", e->raw.text);
		break;
	case N_CHAR:
		snprintf(buf + n, cap - n, "'%s'", e->raw.text);
		break;
	default:
		snprintf(buf + n, cap - n, "%s", e->kind == N_INT ? e->raw.text : "...");
	}
}

static const char *txt(char *buf, size_t cap, const struct node *e)
{
	buf[0] = '\0';
	show(buf, cap, e);
	return buf;
}

/* does n, or anything under it, satisfy pred(it, a, b)? */
struct find {
	int (*pred)(const struct node *, const struct node *, const struct node *);
	const struct node *a, *b;
	int found;
};

static void find_walk(void *ctx, const struct node *c, const struct node *p)
{
	struct find *f = ctx;

	(void)p;
	if (f->found)
		return;
	if (f->pred(c, f->a, f->b))
		f->found = 1;
	else
		ast_each(c, find_walk, f);
}

static int contains(const struct node *n, int (*pred)(const struct node *, const struct node *, const struct node *),
                    const struct node *a, const struct node *b)
{
	struct find f;

	f.pred = pred;
	f.a = a;
	f.b = b;
	f.found = 0;
	find_walk(&f, n, NULL);
	return f.found;
}

static int is_unwrap(const struct node *n, const struct node *e, const struct node *unused)
{
	(void)unused;
	return (n->kind == N_OR && same(n->or_.expr, e)) || (n->kind == N_PROP && same(n->unary.operand, e));
}

static int is_write(const struct node *n, const struct node *e, const struct node *unused)
{
	(void)unused;
	return (n->kind == N_ASSIGN && same(n->bin.lhs, e)) || (n->kind == N_INCDEC && same(n->unary.operand, e));
}

static int is_index(const struct node *n, const struct node *m, const struct node *k)
{
	return n->kind == N_INDEX && same(n->index.base, m) && same(n->index.index, k);
}

/* m[k].f = ..., m[k].n++: the place is changed in place, which a copy out
 * of the map (get) can't do */
static int is_write_into(const struct node *n, const struct node *m, const struct node *k)
{
	const struct node *p = n->kind == N_ASSIGN ? n->bin.lhs : n->kind == N_INCDEC ? n->unary.operand : NULL;

	return p && contains(p, is_index, m, k);
}

/* the one statement of a block, or NULL */
static const struct node *single(const struct node *blk)
{
	if (!blk || blk->kind != N_BLOCK || !blk->block.stmts || blk->block.stmts->next)
		return NULL;
	return blk->block.stmts;
}

/* what a branch does with its one statement: 1 assigns a place (*lhs), 2
 * returns a value, 0 anything else */
static int classify(const struct node *s, const struct node **lhs)
{
	if (!s)
		return 0;
	if (s->kind == N_ASSIGN && s->bin.op == T_ASSIGN && pure(s->bin.lhs)) {
		*lhs = s->bin.lhs;
		return 1;
	}
	return s->kind == N_RETURN && s->return_.value ? 2 : 0;
}

/* the branches (blocks) all do the same one thing; 1 or 2 as classify, else
 * 0; for 1, *place is what they assign */
static int uniform(const struct node *const *blks, int n, const struct node **place)
{
	const struct node *lhs = NULL, *l2 = NULL;
	int k = 0, i, c;

	for (i = 0; i < n; i++) {
		c = classify(single(blks[i]), &l2);
		if (!c || (i && c != k) || (c == 1 && i && !same(lhs, l2)))
			return 0;
		k = c;
		lhs = l2;
	}
	*place = lhs;
	return k;
}

static int is_lit(const struct node *n)
{
	return n->kind == N_INT || n->kind == N_STR || n->kind == N_CHAR ||
	       (n->kind == N_FIELD && n->field.base->kind == N_IDENT && !n->field.base->ident.mod &&
	        n->field.base->ident.name[0] >= 'A' && n->field.base->ident.name[0] <= 'Z'); /* Enum.Variant */
}

/* the value a condition compares with == against constants, alone or
 * joined by ||; else NULL */
static const struct node *lit_subject(const struct node *c)
{
	const struct node *l, *r;

	if (c->kind != N_BINARY)
		return NULL;
	if (c->bin.op == T_OROR) {
		l = lit_subject(c->bin.lhs);
		r = lit_subject(c->bin.rhs);
		return l && r && same(l, r) ? l : NULL;
	}
	if (c->bin.op != T_EQ)
		return NULL;
	if (is_lit(c->bin.rhs) && pure(c->bin.lhs))
		return c->bin.lhs;
	if (is_lit(c->bin.lhs) && pure(c->bin.rhs))
		return c->bin.rhs;
	return NULL;
}

/* cond is `E op none` (either side); E, or NULL */
static const struct node *none_test(const struct node *c, enum tok_kind op)
{
	if (c->kind != N_BINARY || c->bin.op != op)
		return NULL;
	if (c->bin.rhs->kind == N_NONE && pure(c->bin.lhs))
		return c->bin.lhs;
	if (c->bin.lhs->kind == N_NONE && pure(c->bin.rhs))
		return c->bin.rhs;
	return NULL;
}

/* if x != none { ... x or { } ... } */
static void rule_bind(struct vet *v, const struct node *n)
{
	const struct node *e;
	char b[96];

	if (n->if_.bind || !(e = none_test(n->if_.cond, T_NE)))
		return;
	if (contains(n->if_.then, is_unwrap, e, NULL) && !contains(n->if_.then, is_write, e, NULL))
		hit(v, n, "bind", "'%s != none', and the body unwraps it: if v := %s { ... v ... } gives the value, narrowed",
		    txt(b, sizeof b, e), b);
}

/* if m.has(k) { ... m[k] ... } */
static void rule_get(struct vet *v, const struct node *n)
{
	const struct node *c = n->if_.cond, *f;
	char b[96], k[96];

	if (n->if_.bind || c->kind != N_CALL || !c->call.args || c->call.args->next)
		return;
	f = c->call.callee;
	if (f->kind != N_FIELD || strcmp(f->field.name, "has") != 0 || !pure(f->field.base) || !pure(c->call.args))
		return;
	if (contains(n->if_.then, is_index, f->field.base, c->call.args) &&
	    !contains(n->if_.then, is_write_into, f->field.base, c->call.args))
		hit(v, n, "get", "'%s.has(%s)', and the body reads %s[%s]: if v := %s.get(%s) { ... v ... } reads it once",
		    txt(b, sizeof b, f->field.base), txt(k, sizeof k, c->call.args), b, k, b, k);
}

/* an if / else if chain, from its first if */
static void vet_if(struct vet *v, const struct node *s)
{
	const struct node *n, *subj = NULL, *x;
	const struct node *blks[64];
	const struct node *place = NULL;
	int conds = 0, nb = 0, lits = 1, binds = 0, final_else = 0, u;
	char b[96];

	for (n = s; n; n = n->if_.els && n->if_.els->kind == N_IF ? n->if_.els : NULL) {
		conds++;
		binds += n->if_.bind != NULL;
		rule_bind(v, n);
		rule_get(v, n);
		x = n->if_.bind ? NULL : lit_subject(n->if_.cond);
		if (!x || (subj && !same(subj, x)))
			lits = 0;
		else
			subj = x;
		if (nb < 63)
			blks[nb++] = n->if_.then;
		if (n->if_.els && n->if_.els->kind == N_BLOCK) {
			final_else = 1;
			blks[nb++] = n->if_.els;
		}
	}
	if (lits && (conds >= 4 || (conds == 3 && final_else)))
		hit(v, s, "chain", "%d comparisons of %s with constants: match %s { ... else { } }", conds, txt(b, sizeof b, subj),
		    b);
	if (final_else && !binds && nb < 64 && (u = uniform(blks, nb, &place))) {
		if (u == 1)
			hit(v, s, "value-if", "every branch only assigns %s: %s = if ... { } else { } says it once",
			    txt(b, sizeof b, place), b);
		else
			hit(v, s, "value-if", "every branch only returns: return if ... { } else { }");
	}
}

/* match e { P { return a } ... else { return b } } */
static void vet_match(struct vet *v, const struct node *m)
{
	const struct node *a, *place = NULL;
	const struct node *blks[64];
	int nb = 0, u;
	char b[96];

	if (!m->match.expr)
		return;
	for (a = m->match.arms; a; a = a->next) {
		if (nb >= 64)
			return;
		blks[nb++] = a->arm.body;
	}
	if (nb < 2) /* (without an else the checker makes it an enum's, every variant: all of it) */
		return;
	if ((u = uniform(blks, nb, &place))) {
		if (u == 1)
			hit(v, m, "value-match", "every arm only assigns %s: %s = match ... { } says it once",
			    txt(b, sizeof b, place), b);
		else
			hit(v, m, "value-match", "every arm only returns: return match ... { }");
	}
}

/* if x == none { return } ... x or { } ...: the statements after s */
static void rule_guard(struct vet *v, const struct node *s)
{
	const struct node *e, *last, *r;
	char b[96];

	if (s->if_.bind || s->if_.els || !s->next || !(e = none_test(s->if_.cond, T_EQ)) || !s->if_.then->block.stmts)
		return;
	for (last = s->if_.then->block.stmts; last->next; last = last->next) {
	}
	if (last->kind != N_RETURN && last->kind != N_BREAK && last->kind != N_CONTINUE)
		return;
	for (r = s->next; r; r = r->next)
		if (contains(r, is_write, e, NULL))
			return;
	for (r = s->next; r; r = r->next)
		if (contains(r, is_unwrap, e, NULL)) {
			hit(v, s, "guard", "'%s == none' leaves, and %s is unwrapped after: v := %s or { %s } says it once",
			    txt(b, sizeof b, e), b, b, last->kind == N_RETURN ? "return ..." : last->kind == N_BREAK ? "break" : "continue");
			return;
		}
}

static void vet_stmts(struct vet *v, const struct node *first)
{
	const struct node *s;

	for (s = first; s; s = s->next) {
		if (s->kind == N_IF) {
			vet_if(v, s);
			rule_guard(v, s);
		} else if (s->kind == N_MATCH) {
			vet_match(v, s);
		}
	}
}

static void walk(void *ctx, const struct node *c, const struct node *p)
{
	(void)p;
	if (c->kind == N_BLOCK)
		vet_stmts(ctx, c->block.stmts);
	ast_each(c, walk, ctx);
}

int vet_file(FILE *out, const struct node *root)
{
	struct vet v;

	v.out = out;
	v.hits = 0;
	ast_each(root, walk, &v);
	return v.hits;
}
