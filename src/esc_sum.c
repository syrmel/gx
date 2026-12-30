/* The escape pass, summaries: what a call may do with its arguments (stores
 * through them, writes, keeps, returns), per function and per function
 * type, read from the marks of a signature or computed to a fixpoint over
 * the whole program by the walk of escape.c. */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "esc_int.h"

struct sym *all_fns; /* the checker's function list, for fsum_type */

struct sym *all_methods;

/* Does fn, its first parameter (a method's receiver) left out when bound,
 * have function type ft? */
int fn_has_type(const struct node *fn, const struct type *ft, int bound)
{
	const struct node *p = fn->fn.params;
	int i;

	if (fn->ty != ft->elem || (fn->fn.recv && !bound))
		return 0;
	if (bound && !fn->fn.recv) {
		if (!p)
			return 0;
		p = p->next;
	}
	for (i = 0; p; p = p->next, i++)
		if (i >= ft->nparams || p->ty != ft->params[i])
			return 0;
	return i == ft->nparams;
}

/* y's summary, its parameter i as parameter i + by */
static void fsum_add(struct fsum *f, const struct sym *y, int by)
{
	int i;

	f->stores |= y->stores << by;
	f->fresh |= y->sfresh << by;
	for (i = 0; y->ssrc && i + by < 64; i++)
		f->src[i + by] |= y->ssrc[i] << by;
	f->writes |= y->writes << by;
	f->keeps |= y->keeps << by;
	f->rets |= y->rets << by;
}

/* A call through a value of type ft: parameter 0 is the value (its context),
 * the arguments follow. It may call any function of that type used as a
 * value (which ignores the context), or any bound one whose remaining type
 * it is (whose first parameter is the context). Methods are bound only. */
void fsum_type(const struct type *ft, struct fsum *f)
{
	const struct sym *y;

	memset(f, 0, sizeof *f);
	f->name = "this function value";
	f->value = 1;
	for (y = all_fns; y; y = y->allnext) {
		if (y->addr_taken && fn_has_type(y->decl, ft, 0))
			fsum_add(f, y, 1);
		if (y->bound && fn_has_type(y->decl, ft, 1))
			fsum_add(f, y, 0);
	}
	for (y = all_methods; y; y = y->next)
		if (y->bound && fn_has_type(y->decl, ft, 1))
			fsum_add(f, y, 0);
}

/* The one function a call through a value goes to, when the value is an
 * immutable local that can only hold what it was made with: w := I(&x)
 * (or I(x)) for w.m(...), x's method m (*bound 1: it takes the value's
 * context, the receiver); f := g for f(...), g (*bound 0). NULL: any
 * function of the type may be called (fsum_type's union). */
const struct sym *known_callee(const struct node *call, int *bound)
{
	const struct node *callee = call->call.callee, *w, *v;
	const struct type *ct;
	const struct sym *y, *x;

	w = callee->kind == N_FIELD ? callee->field.base : callee;
	if (w->kind != N_IDENT || !(x = w->sym) || x->kind != SYM_VAR || !x->decl || x->decl->kind != N_LET ||
	    (x->decl->let.is_mut && (x->modified || x->reassigned || x->addr_taken || x->amp_taken)))
		return NULL; /* (a mut one never changed, nor its address taken, still holds what it was made with:
		              * mut says it is written through, not that it changes) */
	if (!(v = x->decl->let.value)) /* if v := opt, a select arm's binding: a value from elsewhere */
		return NULL;
	if (callee->kind == N_IDENT) {
		*bound = 0;
		return v->kind == N_IDENT && v->sym && v->sym->kind == SYM_FN && v->sym->decl && !v->sym->decl->fn.recv ?
		       v->sym : NULL;
	}
	if (!w->ty || w->ty->kind != TY_IFACE || v->kind != N_PCAST || v->ty != w->ty || !v->unary.operand->ty)
		return NULL;
	ct = v->unary.operand->ty;
	if (ct->kind == TY_PTR)
		ct = ct->elem;
	for (y = all_methods; y; y = y->next) {
		const struct type *rt = y->decl->fn.recv->ty;

		if ((rt->kind == TY_PTR ? rt->elem : rt) == ct && strcmp(y->name, callee->field.name) == 0) {
			*bound = 1;
			return y;
		}
	}
	return NULL;
}

/* A call through an expression of function type (not a function's name) */
int is_fn_value_call(const struct node *call)
{
	const struct node *callee = call->call.callee;
	const struct sym *y = callee->sym;

	return callee->ty && callee->ty->kind == TY_FN && !(y && y->kind != SYM_VAR);
}

/* fn's parameters declared into, the receiver first (stage D: data
 * it makes may be stored through them); none for a function not marked */
uint64_t into_bits(const struct node *fn)
{
	const struct node *p;
	uint64_t b = 0;
	int i = 0;

	for (p = fn->fn.recv ? fn->fn.recv : fn->fn.params; p && i < 64;
	     p = p == fn->fn.recv ? fn->fn.params : p->next, i++)
		if (p->param.is_into)
			b |= pbit(i);
	return b;
}

/* fn's parameters declared keep, and those declared mut, receiver first;
 * none for a function not marked */
uint64_t keep_bits(const struct node *fn, uint64_t *mut)
{
	const struct node *p;
	uint64_t b = 0;
	int i = 0;

	*mut = 0;
	for (p = fn->fn.recv ? fn->fn.recv : fn->fn.params; p && i < 64;
	     p = p == fn->fn.recv ? fn->fn.params : p->next, i++) {
		if (p->param.is_keep)
			b |= pbit(i);
		if (p->param.is_mut)
			*mut |= pbit(i);
	}
	return b;
}

/* the parameters (call_arg's
 * order) a marked function's result may come from, by their types alone:
 * what a result may point at, as today's rets, but from the signature */
uint64_t src_bits(const struct node *fn)
{
	const struct node *p;
	const struct type *r = fn->ty; /* (what it returns can only be what its result's type holds: a
	                                  pointer cast is from &void, which holds anything) */
	uint64_t b = 0;
	int i;

	for (p = fn->fn.recv ? fn->fn.recv : fn->fn.params, i = 0; p && i < 64;
	     p = p == fn->fn.recv ? fn->fn.params : p->next, i++)
		if (type_source(p->ty, r))
			b |= pbit(i);
	return b;
}

/* the same of a marked fn type: bit 0 its context (what it is bound to,
 * of any type), then its parameters */
static uint64_t src_bits_type(const struct type *t)
{
	uint64_t b = type_source(t->elem, t->elem) ? 1 : 0;
	int i;

	for (i = 0; i < t->nparams && i < 63; i++)
		if (type_source(t->params[i], t->elem))
			b |= pbit(i + 1);
	return b;
}

/* a value of a marked fn type t does only what t says, whichever
 * function of it it holds: f (today's union over them) narrowed to that */
void type_mask(const struct type *t, struct fsum *f)
{
	uint64_t allow, k;
	int i;

	if (!t->marked)
		return;
	allow = (t->wctx ? 1 : 0) | (uint64_t)t->pmut << 1;
	f->writes &= allow;
	if (!mkmuted("intotype")) /* and stores what it makes only through into (stage D) */
		f->fresh &= (t->wctx == 2 ? 1 : 0) | (uint64_t)t->pinto << 1;
	if (!mkmuted("keeptype")) { /* keeps only its keep parameters (its context: as today) */
		k = 1 | (uint64_t)t->pkeep << 1;
		f->keeps &= k;
		for (i = 0; i < 64; i++)
			f->src[i] &= k;
	}
	if (!mkmuted("srctype")) /* its result may come from what its type says, whichever function it holds */
		f->rets = src_bits_type(t);                                       /* (item 2) */
}

int call_sum(const struct node *call, struct fsum *f)
{
	const struct node *callee = call->call.callee;
	const struct sym *y = callee->sym;

	if (callee->ty && callee->ty->kind == TY_FN) {
		const struct sym *k;
		int bound;

		if ((k = known_callee(call, &bound))) { /* what fsum_type adds for k, alone */
			memset(f, 0, sizeof *f);
			f->name = "this function value";
			f->value = 1;
			fsum_add(f, k, bound ? 0 : 1);
		} else {
			fsum_type(callee->ty, f);
		}
		if (callee->kind == N_FIELD && callee->field.base->ty && callee->field.base->ty->kind == TY_IFACE)
			f->name = "this call through an interface";
		type_mask(callee->ty, f);
		return 1;
	}
	if (!y || y->kind != SYM_FN)
		return 0;
	f->stores = y->stores;
	/* (stage D): what it may store of its own, from its signature: into */
	f->fresh = y->decl && y->decl->kind == N_FN && !mkmuted("intocall") ? into_bits(y->decl)
	                                                                                        : y->sfresh;
	if (y->ssrc)
		memcpy(f->src, y->ssrc, sizeof f->src);
	else
		memset(f->src, 0, sizeof f->src);
	f->writes = y->writes;
	f->keeps = y->keeps;
	f->rets = y->rets;
	if (y->decl && y->decl->kind == N_FN && !mkmuted("keepcall")) {
		/* (stage D): what it keeps or returns, from its signature: keep; any of them may be stored
		 * through any parameter it stores through (which are its mut ones, or channels) */
		uint64_t mut, k = keep_bits(y->decl, &mut);
		int i;

		f->keeps = k;
		f->rets = mkmuted("srccall") ? k : src_bits(y->decl); /* what its result's type can hold (item 2) */
		for (i = 0; i < 64; i++)
			f->src[i] = k & ~pbit(i);
	}
	f->name = y->name;
	return 1;
}

/* a keep mark matters on t: it may point into an arena, or be a pointer
 * (a local's address, &x, &a[i], may be given for it) */
int keep_relevant(const struct type *t)
{
	return esc_region(t) || t->kind == TY_PTR || is_ptropt(t);
}

/* the parameters y keeps (stores past the call: a pointer, or its data
 * through another parameter) or returns (a pointer: a local's address
 * given for it would outlive the local): what keep marks.
 * Data reached through a parameter in the result needs none: a caller
 * takes a call's result to hold any argument's data anyway (pmask). */
uint64_t kept_or_returned(const struct sym *y, const struct node *fn)
{
	const struct node *p;
	uint64_t kept = y->keeps | (mkmuted("keepret") ? y->rets : 0), out = 0;
	int i;

	/* (returned: no mark; the result is as local and as writable as the arguments its type says it may
	 * come from, item 2) */
	for (i = 0; y->ssrc && i < 64; i++) /* stored through another parameter */
		kept |= y->ssrc[i] & ~pbit(i);
	for (i = 0, p = fn->fn.recv ? fn->fn.recv : fn->fn.params; p && i < 64;
	     p = p == fn->fn.recv ? fn->fn.params : p->next, i++)
		if (keep_relevant(p->ty))
			out |= kept & pbit(i);
	return out;
}
