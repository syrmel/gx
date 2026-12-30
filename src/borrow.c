/* Views of a list are borrows. A view of a list l (l[a..b], *l, l given where a []T
 * is wanted, a call's result that may point into l) points
 * at l's storage, which a push may move: then the view is left on the old
 * storage and writes through it are lost to l. So, statically, per
 * function:
 *
 * 1. while a view of l bound to a local is live (from its binding to its
 *    last use; a use in a loop the binding is outside of lasts to the
 *    loop's end), l doesn't change length: push, extend, insert, pop,
 *    clear and take on l, or l given to a callee that may write it, are
 *    refused, naming the view's last use. (A loop over l reads it in place:
 *    stage E's check of loops, esc_excl.c, keeps l as it is in the body; and
 *    &l[i] beside l given to a writer is stage E's too.)
 * 2. a view of a list is second-class: it lives in locals and arguments.
 *    Stored in memory (a field, an element, a literal, a push), kept by a
 *    callee, bound or spawned, or returned (unless the list is a
 *    parameter's, whose callers then borrow it by rule 1), it is refused;
 *    take() or clone() gives elements of their own.
 *
 * Paths are a local (or parameter) and the fields and elements after it,
 * through local aliases of a list (m := l): a list reached through a call,
 * or through memory another path also reaches, isn't followed (rule 3,
 * run-time records, is deferred: arenas don't free on reallocation, so a
 * stale view loses writes, never memory). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "borrow.h"
#include "escape.h"
#include "types.h"
#include "util.h"
#include "kinds.h"

#define PATHN 128

struct use { const struct sym *y; int pos, line; };
struct loopr { const struct node *n; int start, end; };
struct lpath { const struct sym *root; char path[PATHN]; };
struct view {
	const struct sym *y;      /* the local holding it */
	struct lpath l;           /* the list it views */
	int from, until;          /* positions it is live in */
	const struct node *at;    /* where it was made */
	int last_line;            /* its last use */
};
struct alias { const struct sym *y; struct lpath l; };
struct decl { const struct sym *y; int pos; };

struct bw {
	struct checker *c;
	const struct node *fn;
	int pos;
	struct use *uses; int nuses, cuses;
	struct loopr *loops; int nloops, cloops;
	struct decl *decls; int ndecls, cdecls;
	struct view *views; int nviews, cviews;
	struct alias *aliases; int naliases, caliases;
	int sum;                  /* computing the summary (vrets): no errors; a parameter is a view of itself */
	uint64_t vrets;
};

#define GROW(arr, n, cap) do { \
	if ((n) == (cap)) { \
		(cap) = (cap) ? 2 * (cap) : 16; \
		(arr) = realloc((arr), sizeof *(arr) * (size_t)(cap)); \
		if (!(arr)) \
			die("out of memory"); \
	} \
} while (0)

static int is_list(const struct type *t)
{
	return t && t->kind == TY_PTR && t->list;
}

static int decl_pos(const struct bw *b, const struct sym *y)
{
	int i;

	for (i = 0; i < b->ndecls; i++)
		if (b->decls[i].y == y)
			return b->decls[i].pos;
	return 0; /* a parameter, or bound by a loop, match arm or if: before its uses */
}

/* ---- pass 1: positions, uses, loops ---- */

static void walk1(void *ctx, const struct node *n, const struct node *parent);

static void visit1(struct bw *b, const struct node *n)
{
	int k = -1;

	b->pos++;
	if (n->kind == N_LET && n->sym) {
		GROW(b->decls, b->ndecls, b->cdecls);
		b->decls[b->ndecls].y = n->sym;
		b->decls[b->ndecls++].pos = b->pos;
	}
	if (n->kind == N_IDENT && n->sym && n->sym->kind == SYM_VAR) {
		GROW(b->uses, b->nuses, b->cuses);
		b->uses[b->nuses].y = n->sym;
		b->uses[b->nuses].pos = b->pos;
		b->uses[b->nuses++].line = src_line(n->line);
	}
	if (n->kind == N_FOR) {
		GROW(b->loops, b->nloops, b->cloops);
		k = b->nloops++;
		b->loops[k].n = n;
		b->loops[k].start = b->pos;
	}
	ast_each(n, walk1, b);
	if (k >= 0)
		b->loops[k].end = b->pos;
}

static void walk1(void *ctx, const struct node *n, const struct node *parent)
{
	(void)parent;
	visit1(ctx, n);
}

/* the last position y is live at: its last use, or the end of the
 * outermost loop around a use that y is declared outside of; *line: the
 * line of its last use in the text */
static int live_until(const struct bw *b, const struct sym *y, int *line)
{
	int i, j, m = 0, d = decl_pos(b, y), lp = 0;

	for (i = 0; i < b->nuses; i++) {
		const struct use *u = &b->uses[i];
		int p = u->pos;

		if (u->y != y)
			continue;
		for (j = 0; j < b->nloops; j++) /* the outermost loop around the use that the declaration isn't in */
			if (b->loops[j].start < p && p <= b->loops[j].end && b->loops[j].start > d) {
				if (b->loops[j].end > p)
					p = b->loops[j].end;
				break;
			}
		if (p > m)
			m = p;
		if (u->pos > lp)
			lp = u->pos, *line = u->line;
	}
	return m;
}

/* ---- paths ---- */

static int path_of(const struct bw *b, const struct node *e, struct lpath *r)
{
	size_t k;
	int i;

	switch (e->kind) {
	case N_IDENT:
		if (!e->sym || e->sym->kind != SYM_VAR)
			return 0;
		for (i = b->naliases - 1; i >= 0; i--)
			if (b->aliases[i].y == e->sym) {
				*r = b->aliases[i].l;
				return 1;
			}
		r->root = e->sym;
		r->path[0] = 0;
		return 1;
	case N_FIELD:
		if (!e->field.base->ty || !path_of(b, e->field.base, r))
			return 0;
		k = strlen(r->path);
		return snprintf(r->path + k, PATHN - k, ".%s", e->field.name) < (int)(PATHN - k);
	case N_INDEX:
		if (!path_of(b, e->index.base, r))
			return 0;
		k = strlen(r->path);
		return snprintf(r->path + k, PATHN - k, "[]") < (int)(PATHN - k);
	case N_UNARY:
		return e->unary.op == T_STAR && path_of(b, e->unary.operand, r);
	case N_PROP: case N_WRAP: case N_PCAST:
		return path_of(b, e->unary.operand, r);
	case N_MATCH: case N_STR: case N_NONE: case N_BINARY: case N_CALL: case N_SLICE: case N_OR:
	case N_SLIT: case N_ALIT: case N_MLIT: case N_COND: case NK_DECL: case NK_STMT: case NK_SCALAR:
	case NK_TEXT:
		break;
	}
	return 0;
}

/* does one path contain the other (or are they the same)? */
static int overlap(const struct lpath *a, const struct lpath *c)
{
	size_t ka = strlen(a->path), kc = strlen(c->path);
	const char *s = ka < kc ? c->path : a->path;
	size_t k = ka < kc ? ka : kc;

	return a->root == c->root && strncmp(a->path, c->path, k) == 0 &&
	       (s[k] == 0 || s[k] == '.' || s[k] == '[');
}

static const char *pname(const struct lpath *l, char *buf, size_t n)
{
	snprintf(buf, n, "%s%s", l->root->name, l->path);
	return buf;
}

/* ---- views ---- */

static const struct node *call_arg(const struct node *call, int i)
{
	const struct node *callee = call->call.callee, *a = call->call.args;

	if (callee->kind == N_FIELD && callee->sym && callee->sym->kind == SYM_FN && callee->sym->decl &&
	    callee->sym->decl->fn.recv) {
		if (i == 0)
			return callee->field.base;
		i--;
	}
	for (; a && i > 0; i--)
		a = a->next;
	return a;
}

static const struct sym *user_fn(const struct node *call)
{
	const struct sym *y = call->call.callee->sym;

	return y && y->kind == SYM_FN && y->decl && y->decl->kind == N_FN ? y : NULL;
}

/* if e's value is a view of a list, the list's path */
static int view_of(const struct bw *b, const struct node *e, struct lpath *r)
{
	const struct node *x;
	const struct sym *y;
	int i;

	switch (e->kind) {
	case N_UNARY:
		if (e->unary.op == T_STAR && is_list(e->unary.operand->ty))
			return path_of(b, e->unary.operand, r); /* *l */
		return 0;
	case N_SLICE:
		return view_of(b, e->slice.base, r);
	case N_IDENT:
		for (i = b->nviews - 1; i >= 0; i--)
			if (b->views[i].y && b->views[i].y == e->sym) {
				*r = b->views[i].l;
				return 1;
			}
		if (b->sum && e->sym && e->sym->kind == SYM_VAR && e->sym->decl && e->sym->decl->kind == N_PARAM &&
		    e->ty && e->ty->kind == TY_SLICE) /* a []T parameter: (in the summary) a view of its own */
			return path_of(b, e, r);
		return 0;
	case N_PCAST: case N_WRAP: case N_PROP:
		return view_of(b, e->unary.operand, r);
	case N_COND:
		return view_of(b, e->if_.then, r) || view_of(b, e->if_.els, r);
	case N_OR:
		return view_of(b, e->or_.expr, r) || (e->or_.value && view_of(b, e->or_.value, r));
	case N_MATCH:
		for (x = e->match.arms; x; x = x->next)
			if (view_of(b, x->arm.body, r))
				return 1;
		return 0;
	case N_CALL: /* a result that may point into a list given, or a view given */
		if (!(y = user_fn(e)) || !e->ty || !esc_region(e->ty))
			return 0;
		for (i = 0; i < 64 && (x = call_arg(e, i)); i++)
			if ((y->vrets >> i & 1) && (view_of(b, x, r) || (is_list(x->ty) && path_of(b, x, r))))
				return 1;
		return 0;
	case N_STR: case N_NONE: case N_BINARY: case N_INDEX: case N_FIELD: case N_SLIT: case N_ALIT:
	case N_MLIT: case NK_DECL: case NK_STMT: case NK_SCALAR: case NK_TEXT:
		break;
	}
	return 0;
}

static void second_class(struct bw *b, const struct node *at, const struct lpath *l, const char *how)
{
	char p[PATHN + 64];

	if (b->sum)
		return;
	cerr(b->c, at, E2001, "a view of the list '%s' can't be %s: it is a borrow, and lives in locals and arguments "
	     "(%s.take() gives the elements as a slice of their own, .clone() a copy)", pname(l, p, sizeof p), how,
	     p);
}

static void no_view(struct bw *b, const struct node *e, const char *how)
{
	struct lpath l;

	if (e && view_of(b, e, &l))
		second_class(b, e, &l, how);
}

/* l (path c) changes length at node at: no live view of it may see that */
static void change(struct bw *b, const struct node *at, const struct lpath *c, const char *what)
{
	char p[PATHN + 8], q[PATHN + 8];
	int i;

	if (b->sum)
		return;
	for (i = 0; i < b->nviews; i++) {
		const struct view *v = &b->views[i];

		if (!(v->from < b->pos && b->pos <= v->until) || !overlap(&v->l, c))
			continue;
		cerr(b->c, at, E2002, "'%s' %s here while '%s', a view of '%s' made at line %d, is still used (to line %d); a "
		     "list that changes length may move its elements, leaving the view behind (sentence 4: while you "
		     "change something, nothing else touches it): finish with %s first, or take its elements with .take() "
		     "or .clone()",
		     pname(c, p, sizeof p), what, v->y->name, pname(&v->l, q, sizeof q), src_line(v->at->line),
		     v->last_line, v->y->name);
	}
}

static void add_view(struct bw *b, const struct sym *y, const struct lpath *l, const struct node *at, int until,
                     int last_line)
{
	GROW(b->views, b->nviews, b->cviews);
	b->views[b->nviews].y = y;
	b->views[b->nviews].l = *l;
	b->views[b->nviews].from = b->pos;
	b->views[b->nviews].until = until;
	b->views[b->nviews].at = at;
	b->views[b->nviews++].last_line = last_line;
}

/* local y is given e: a view of a list (y is one too, while live), or a list (y names it) */
static void bind(struct bw *b, const struct sym *y, const struct node *e, const struct node *at)
{
	struct lpath l;

	if (view_of(b, e, &l)) {
		int line = 0, until = live_until(b, y, &line);

		add_view(b, y, &l, at, until, line);
	} else if (is_list(e->ty) && path_of(b, e, &l) && l.root != y) {
		GROW(b->aliases, b->naliases, b->caliases);
		b->aliases[b->naliases].y = y;
		b->aliases[b->naliases++].l = l;
	}
}

/* ---- pass 2: views, changes, where views go ---- */

/* bit of parameter y of fn (the receiver first), or 0 */
static uint64_t param_bit(const struct node *fn, const struct sym *y)
{
	const struct node *p;
	int i = 0;

	if (fn->fn.recv && (i = 1, fn->fn.recv->sym == y))
		return 1;
	for (p = fn->fn.params; p && i < 64; p = p->next, i++)
		if (p->sym == y)
			return (uint64_t)1 << i;
	return 0;
}

static int grows(const char *m)
{
	return !strcmp(m, "push") || !strcmp(m, "extend") || !strcmp(m, "insert") || !strcmp(m, "pop") ||
	       !strcmp(m, "clear") || !strcmp(m, "take");
}

static void call2(struct bw *b, const struct node *n)
{
	const struct node *callee = n->call.callee, *x;
	const struct sym *y = callee->sym;
	struct lpath l;
	int i;

	if (!y && callee->kind == N_FIELD && callee->field.base->ty && callee->field.base->ty->kind == TY_SLICE) {
		const struct node *base = callee->field.base;
		const char *m = callee->field.name;

		if (!strcmp(m, "push"))
			no_view(b, n->call.args, "pushed");
		if (!strcmp(m, "insert") && n->call.args)
			no_view(b, n->call.args->next, "inserted");
		if (grows(m) && base->kind == N_UNARY && base->unary.op == T_STAR && is_list(base->unary.operand->ty) &&
		    path_of(b, base->unary.operand, &l))
			change(b, n, &l, strcmp(m, "take") == 0 ? "is taken" : strcmp(m, "pop") == 0 ||
			       strcmp(m, "clear") == 0 ? "shrinks" : "grows");
		return;
	}
	if (y && y->kind == SYM_BUILTIN && (!strcmp(y->name, "bind") || !strcmp(y->name, "spawn")))
		for (x = n->call.args; x; x = x->next)
			no_view(b, x, "bound");
	if (!(y = user_fn(n)))
		return;
	for (i = 0; i < 64 && (x = call_arg(n, i)); i++) {
		if (y->keeps >> i & 1)
			no_view(b, x, "kept by the function it is given to");
		if ((y->writes >> i & 1) && x->ty && x->ty->kind != TY_SLICE && path_of(b, x, &l))
			change(b, n, &l, "may change"); /* (&l[i] beside it: stage E's, esc_excl.c) */
	}
}

static void walk2(void *ctx, const struct node *n, const struct node *parent);

static void visit2(struct bw *b, const struct node *n)
{
	const struct node *x;
	struct lpath l;

	b->pos++;
	switch (n->kind) {
	case N_LET:
		if (n->sym && n->let.value)
			bind(b, n->sym, n->let.value, n);
		break;
	case N_ASSIGN:
		if (n->bin.op != T_ASSIGN)
			break;
		if (n->bin.lhs->kind == N_IDENT && n->bin.lhs->sym && n->bin.lhs->sym->kind == SYM_VAR)
			bind(b, n->bin.lhs->sym, n->bin.rhs, n);
		else
			no_view(b, n->bin.rhs, "stored");
		break;
	case N_RETURN:
		if (n->return_.value && view_of(b, n->return_.value, &l)) {
			if (!(l.root->decl && l.root->decl->kind == N_PARAM))
				second_class(b, n->return_.value, &l, "returned (the list is this function's own)");
			else
				b->vrets |= param_bit(b->fn, l.root);
		}
		break;
	case N_SLIT:
		for (x = n->slit.inits; x; x = x->next)
			no_view(b, x->finit.value, "stored");
		break;
	case N_ALIT:
		for (x = n->alit.elems; x; x = x->next)
			no_view(b, x, "stored");
		break;
	case N_MLIT:
		for (x = n->mlit.vals; x; x = x->next)
			no_view(b, x, "stored");
		break;
	case N_SPAWN:
		if (n->defer_.body && n->defer_.body->kind == N_CALL)
			for (x = n->defer_.body->call.args; x; x = x->next)
				no_view(b, x, "given to a task");
		break;
	case N_CALL:
		call2(b, n);
		break;
	case N_BLOCK: case N_INCDEC: case N_IF: case N_FOR: case N_BREAK: case N_CONTINUE: case N_DEFER:
	case N_POOL: case N_GROUP: case N_MATCH: case N_ARM: case N_SELECT: case N_IDENT: case N_STR:
	case N_NONE: case N_UNARY: case N_BINARY: case N_INDEX: case N_SLICE: case N_FIELD: case N_PROP:
	case N_OR: case N_COND: case N_WRAP: case N_PCAST: case NK_DECL: case NK_SCALAR: case NK_TEXT:
		break;
	}
	ast_each(n, walk2, b);
}

static void walk2(void *ctx, const struct node *n, const struct node *parent)
{
	(void)parent;
	visit2(ctx, n);
}

static uint64_t walk_fn(struct checker *c, struct node *fn, int sum)
{
	struct bw b;

	if (fn->kind != N_FN || !fn->fn.body || fn->fn.generic)
		return 0;
	memset(&b, 0, sizeof b);
	b.c = c;
	b.fn = fn;
	b.sum = sum;
	visit1(&b, fn->fn.body);
	b.pos = 0;
	visit2(&b, fn->fn.body);
	free(b.uses);
	free(b.loops);
	free(b.decls);
	free(b.views);
	free(b.aliases);
	return b.vrets;
}

int borrow_sum(struct checker *c, struct node *fn)
{
	uint64_t v = walk_fn(c, fn, 1);

	if (!fn->sym || (fn->sym->vrets | v) == fn->sym->vrets)
		return 0;
	fn->sym->vrets |= v;
	return 1;
}

void borrow_fn(struct checker *c, struct node *fn)
{
	(void)walk_fn(c, fn, 0);
}
