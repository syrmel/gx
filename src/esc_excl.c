/* The escape pass, exclusivity (CONCEPTS sentence 4, INVARIANTS section
 * 7, the judgment K): while a path is held, no change of an overlapping
 * path. Stage E: the paths an expression names, the arguments of a call
 * that overlap where the callee may change one, and what changes a
 * collection a loop reads in place. The rest of K is rule 10, rule 12 and
 * rule 16 in escape.c, and the borrow pass of borrow.c. */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "esc_int.h"
#include "kinds.h"

/* Stage E (sentence 4: while you change something, nothing else
 * touches it), checked from what is written in the function in hand.
 * e's path, if it names part of a variable: the variable (*root), then
 * .f for a field and [] for an element (any index, any key, a slice of
 * it), through pointers alike ("x.f[].g"); 0 for anything else (a call's
 * result, a pointer read from memory and followed: what it reaches can't
 * be named, so it isn't checked) */
int path_of(const struct node *e, const struct sym **root, char *buf, size_t n)
{
	size_t k;

	switch (e->kind) {
	case N_IDENT:
		if (!e->sym || e->sym->kind != SYM_VAR)
			return 0;
		if (e->sym->alias && !mkmuted("exclalias")) { /* a name for part of something: that part */
			*root = e->sym->xroot ? e->sym->xroot : e->sym->alias;
			snprintf(buf, n, "%s", e->sym->xroot ? e->sym->xpath : "");
			return 1;
		}
		*root = e->sym;
		buf[0] = 0;
		return 1;
	case N_FIELD:
		if (!path_of(e->field.base, root, buf, n))
			return 0;
		k = strlen(buf);
		return snprintf(buf + k, n - k, ".%s", e->field.name) < (int)(n - k);
	case N_INDEX: case N_SLICE:
		if (!path_of(e->kind == N_INDEX ? e->index.base : e->slice.base, root, buf, n))
			return 0;
		k = strlen(buf);
		return snprintf(buf + k, n - k, "[]") < (int)(n - k);
	case N_UNARY:
		if (e->unary.op != T_AMP && e->unary.op != T_STAR)
			return 0;
		return path_of(e->unary.operand, root, buf, n);
	case N_PROP: case N_WRAP: case N_PCAST:
		return path_of(e->unary.operand, root, buf, n);
	case N_MATCH: case N_STR: case N_NONE: case N_BINARY: case N_CALL: case N_OR: case N_SLIT:
	case N_ALIT: case N_MLIT: case N_COND: case NK_DECL: case NK_STMT: case NK_SCALAR: case NK_TEXT:
		break;
	}
	return 0;
}

/* is path a (of root ra) a prefix of b's, or the same: a contains b */
static int path_within(const struct sym *ra, const char *a, const struct sym *rb, const char *b)
{
	size_t k = strlen(a);

	return ra == rb && strncmp(a, b, k) == 0 && (b[k] == 0 || b[k] == '.' || b[k] == '[');
}

/* is t a function or interface value whose calls may write what
 * it holds (fn (mut)(...), an interface with a fn (mut) method)? A
 * parameter of such a type may change what its argument holds, mut or not:
 * its type says so */
static int holds_writer(const struct type *t)
{
	const struct field *f;

	if (t->kind == TY_OPTION)
		t = t->elem;
	if (t->kind == TY_FN)
		return t->marked && t->wctx;
	for (f = t->kind == TY_IFACE ? t->fields : NULL; f; f = f->next) /* (its methods: fn types) */
		if (f->type->marked && f->type->wctx)
			return 1;
	return 0;
}

/* the call n's arguments (call_arg's order) its callee may change: a
 * marked function's mut ones and those of a type that writes what it holds,
 * or a marked function type's; none known for anything else */
uint64_t call_muts(const struct node *n, uint64_t *hold)
{
	const struct node *callee = n->call.callee;
	const struct sym *y = callee->sym;
	const struct node *p;
	uint64_t mut = 0, h = 0;
	int i;

	if (hold)
		*hold = 0;
	if (callee->ty && callee->ty->kind == TY_FN && !(y && y->kind == SYM_FN)) {
		const struct type *ft = callee->ty;

		if (!ft->marked)
			return 0;
		mut = (ft->wctx ? 1 : 0) | (uint64_t)ft->pmut << 1;
		for (i = 0; i < ft->nparams && i < 63; i++)
			if (holds_writer(ft->params[i]) && !mkmuted("holder"))
				h |= pbit(i + 1);
		if (hold)
			*hold = h & ~mut;
		return mut | h;
	}
	if (!(y && y->kind == SYM_FN && y->decl && y->decl->kind == N_FN))
		return 0;
	(void)keep_bits(y->decl, &mut); /* (unmarked: none, and no holder is marked) */
	for (p = y->decl->fn.recv ? y->decl->fn.recv : y->decl->fn.params, i = 0; p && i < 64;
	     p = p == y->decl->fn.recv ? y->decl->fn.params : p->next, i++)
		if (holds_writer(p->ty) && !mkmuted("holder"))
			h |= pbit(i);
	if (hold)
		*hold = h & ~mut;
	return mut | h;
}

/* Stage E at a call: no two arguments name overlapping parts of one
 * variable where the callee may change one of them (f(x, x), f(&o, o.xs),
 * g(&xs, &xs[0])): it would see the change through the other. */
void excl_call(struct esc *s, const struct node *n)
{
	const struct node *a, *b;
	const struct sym *ra, *rb, *y = n->call.callee->sym;
	char pa[128], pb[128];
	uint64_t mut, hold;
	int i, j;

	if (!s->report || mkmuted("excl") || !(mut = call_muts(n, &hold)))
		return;
	for (i = 0; i < 64 && (a = call_arg(n, i)); i++) {
		if (!esc_refs(a->ty) || !path_of(a, &ra, pa, sizeof pa))
			continue;
		for (j = i + 1; j < 64 && (b = call_arg(n, j)); j++) {
			if (!((mut >> i | mut >> j) & 1) || !esc_refs(b->ty) || !path_of(b, &rb, pb, sizeof pb))
				continue;
			if (path_within(ra, pa, rb, pb) || path_within(rb, pb, ra, pa))
				cerr(s->c, b, E2007, "'%s%s' and '%s%s' overlap, and %s may change one (%s) while it uses the other "
				     "(sentence 4: while you change something, nothing else touches it): pass them apart, or one "
				     "alone", ra->name, pa, rb->name, pb, y && y->kind == SYM_FN ? y->name : "the function",
				     (mut & ~hold) >> i & 1 || (mut & ~hold) >> j & 1 ? "mut" :
				     "through a value whose type writes what it holds");
		}
	}
}

/* Stage E in a loop over a map or slice read in place: what changes the
 * collection itself (or something holding it) is refused in its body,
 * here at node at changing path p: an insert, delete or overwrite of a
 * map, a push to a slice, assigning it, or giving it to a callee that may
 * change it. Changing an element in place (xs[i] = v, m[k].f = v) is
 * fine: the collection stays as it was. */
void excl_change(struct esc *s, const struct node *at, const struct sym *root, const char *p)
{
	int k;

	if (!s->report || mkmuted("exclloop")) /* (a loop is only pushed under the marks) */
		return;
	for (k = 0; k < s->niters; k++)
		if (path_within(root, p, s->iters[k].root, s->iters[k].path)) {
			if (strcmp(p, s->iters[k].path))
				cerr(s->c, at, E2008, "'%s%s' may change here, and with it '%s%s', which the loop at line %d reads in "
				     "place (sentence 4: while you change something, nothing else touches it): collect the "
				     "changes, make them after the loop", root->name, p, s->iters[k].root->name,
				     s->iters[k].path, src_line(s->iters[k].n->line));
			cerr(s->c, at, E2009, "'%s%s' may change here while the loop at line %d reads it in place (sentence 4: "
			     "while you change something, nothing else touches it): collect the changes, make them after "
			     "the loop", root->name, p, src_line(s->iters[k].n->line));
		}
}

/* excl_change for the node e changes as a whole (the base of push, a
 * map index assigned, a mut argument) */
void excl_change_expr(struct esc *s, const struct node *at, const struct node *e)
{
	const struct sym *root;
	char p[128];

	if (path_of(e, &root, p, sizeof p)) /* (called inside such a loop) */
		excl_change(s, at, root, p);
}

/* stage E: y, bound in place to e (+ suffix: [] for a loop's element),
 * names that part of e's variable */
void excl_alias(struct esc *s, struct sym *y, const struct node *e, const char *suffix)
{
	const struct sym *root;
	char p[128];
	size_t k;

	if (!y || !y->alias || y->xroot || !path_of(e, &root, p, sizeof p))
		return;
	k = strlen(p);
	snprintf(p + k, sizeof p - k, "%s", suffix);
	y->xroot = root;
	y->xpath = arena_strndup(s->a, p, strlen(p));
}
