/* The escape pass's abstract value (INVARIANTS section 8): what the checker
 * knows of an expression, in one walk over its kinds. Each question (how deep
 * a value lives, how long a place does, whose memory it may reach...) is a
 * field of struct aval, and each kind has one arm that answers all of them,
 * so no kind can be followed for one question and not another. The questions'
 * own functions (vdepth, pmask...) are at the end: each asks for its field.
 *
 * An arm starts from the answers that refuse (av_unknown); every kinder one
 * is written in the arm. Where the fields of a kind disagree, the line says
 * "quirk:": kept so verdicts stay as they were, listed in INVARIANTS. */
#include <limits.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "esc_int.h"
#include "kinds.h"

/* what passes unchanged from a part to the whole, where an arm says so */
#define AV_ALL (AV_HI | AV_LO | AV_CD | AV_PM | AV_PMW | AV_SRC | AV_PTR | AV_OLDER)

/* e is a direct call of a G function that gives back memory it made itself
 * in the arena it is called in: every return of its body is such (rmade),
 * and no parameter's type could be the result's (src_bits: what a caller
 * reads from the signature). */
int made_call(const struct node *e)
{
	const struct sym *f;

	if (!e || e->kind != N_CALL || !(f = e->call.callee->sym) || f->kind != SYM_FN || !f->rmade ||
	    !f->decl || f->decl->kind != N_FN)
		return 0;
	return src_bits(f->decl) == 0;
}

/* y := f(...), never reassigned, its address never taken, f as made_call:
 * y's memory was made where y was (tests/dx item 8) */
int made_var(const struct sym *y)
{
	return y && y->kind == SYM_VAR && !y->reassigned && !y->addr_taken && y->decl && y->decl->kind == N_LET &&
	       made_call(y->decl->let.value);
}

/* R2: b is reached through a field or element of a local of a pool that holds
 * nothing older (the fact rule 23 judges calls by: ref_depth). Everything such
 * a local reaches was made in its pool, a list or slice in one of its fields
 * among it; the walk's fixpoint marks the local older for any store, through
 * any local that may reach the same memory, of something it didn't make
 * (holes 10 and 11), so the fact covers every way in. */
static int held_depth(const struct esc *s, const struct node *b)
{
	int inside = 0;

	for (;;) {
		if (b->kind == N_FIELD && b->field.base->ty)
			b = b->field.base, inside = 1;
		else if (b->kind == N_INDEX)
			b = b->index.base, inside = 1;
		else if (b->kind == N_SLICE)
			b = b->slice.base;
		else if (b->kind == N_UNARY && b->unary.op == T_STAR)
			b = b->unary.operand;
		else
			break;
	}
	if (inside && b->kind == N_IDENT && b->sym && b->sym->kind == SYM_VAR && b->sym->oknown && !b->sym->older &&
	    b->sym->pool > 0 && !(s->fn && s->fn->oblind) && !mkmuted("heldhome"))
		return b->sym->pool;
	return -1;
}

/* Where a slice value's elements live, if known. */
int backing_depth(const struct esc *s, const struct node *b)
{
	if (b->kind == N_IDENT && (is_fresh(b->sym) || made_var(b->sym)))
		return b->sym->pool;
	if (b->kind == N_SLICE)
		return backing_depth(s, b->slice.base);
	if (b->kind == N_UNARY && b->unary.op == T_STAR && b->unary.operand->ty && b->unary.operand->ty->kind == TY_PTR &&
	    b->unary.operand->ty->list) /* *l of a fresh list: its storage is where l was made */
		return backing_depth(s, b->unary.operand);
	return held_depth(s, b);
}

/* bind(f, x) keeps x itself as its context (a pointer), or a copy */
static int bind_by_ptr(const struct node *e)
{
	const struct node *fn = e->call.args->sym->decl;
	const struct type *t = fn->fn.recv ? fn->fn.recv->ty : fn->fn.params->ty;

	return t->kind == TY_PTR || is_ptropt(t);
}

/* a value of type t holds no reference, through a failure or an option too */
int plain_type(const struct type *t)
{
	while (t && (t->kind == TY_RESULT || t->kind == TY_OPTION))
		t = t->elem;
	return t && !has_ref(t);
}

void set_older(struct esc *s, struct sym *y)
{
	if (y && y->kind == SYM_VAR && !y->older) {
		y->older = 1;
		s->changed = 1;
	}
}

/* a value whose memory this walk doesn't follow: nothing can be said of any local */
void set_oblind(struct esc *s)
{
	if (s->fn && !s->fn->oblind) {
		s->fn->oblind = 1;
		s->changed = 1;
	}
}

/* What a call is, as far as its result's memory goes. */
enum call_kind {
	CK_PLAIN,     /* any other call */
	CK_LIFT,      /* lift(v) */
	CK_BIND,      /* bind(f, x) */
	CK_CVIEW,     /* cview(p, n) */
	CK_ERROR,     /* error(..., msg) */
	CK_TAKEPOP,   /* l.take(), l.pop() */
	CK_CSTR,      /* s.cstr(), b.cptr() */
	CK_CONV_VIEW, /* string(p): C memory, or the bytes of s.cstr() / b.cptr() */
	CK_CONV_COPY, /* any other conversion: string(b), string(c) and string(p, n) copy */
};

static enum call_kind call_kind(const struct node *e)
{
	const struct node *callee = e->call.callee;

	if (callee->sym && callee->sym->kind == SYM_TYPE)
		return e->call.args && !e->call.args->next && e->call.args->ty->kind != TY_SLICE && e->call.args->ty != &ty_u8
		               ? CK_CONV_VIEW : CK_CONV_COPY;
	if (is_builtin_call(e, "lift"))
		return CK_LIFT;
	if (is_builtin_call(e, "bind"))
		return CK_BIND;
	if (is_builtin_call(e, "cview"))
		return CK_CVIEW;
	if (is_builtin_call(e, "error"))
		return CK_ERROR;
	if (!callee->sym && callee->kind == N_FIELD && callee->field.base->ty) {
		const char *m = callee->field.name;

		if (!strcmp(m, "cstr") || !strcmp(m, "cptr"))
			return CK_CSTR;
		if (callee->field.base->ty->kind == TY_SLICE && (!strcmp(m, "take") || !strcmp(m, "pop")))
			return CK_TAKEPOP;
	}
	return CK_PLAIN;
}

/* every answer the one that refuses most */
static void av_unknown(const struct esc *s, unsigned want, struct aval *r)
{
	if (want & AV_HI)
		r->hi = s ? s->depth : INT_MAX; /* (no s: hi and cd aren't asked) */
	if (want & AV_LO)
		r->lo = -1; /* assume forever */
	if (want & AV_CD)
		r->cd = s ? s->depth : INT_MAX;
	if (want & AV_PM)
		r->pm = ~(uint64_t)0;
	if (want & AV_PMW)
		r->pmw = ~(uint64_t)0;
	if (want & AV_SRC) {
		r->src.mask = ~(uint64_t)0;
		r->src.fresh = 1;
	}
	if (want & AV_PTR) {
		r->ptr.mask = ~(uint64_t)0;
		r->ptr.local = 1;
		r->ptr.name = NULL;
	}
	if (want & AV_OLDER)
		r->older = -1; /* no arm answered: set_oblind, after the switch */
}

/* the answers for a value with no memory behind it: static, no parameter's,
 * no local's. lo is not touched. */
static void av_none(unsigned want, struct aval *r)
{
	if (want & AV_HI)
		r->hi = -1;
	if (want & AV_CD)
		r->cd = -1;
	if (want & AV_PM)
		r->pm = 0;
	if (want & AV_PMW)
		r->pmw = 0;
	if (want & AV_SRC) {
		r->src.mask = 0;
		r->src.fresh = 0;
	}
	if (want & AV_PTR) {
		r->ptr.mask = 0;
		r->ptr.local = 0;
		r->ptr.name = NULL;
	}
	if (want & AV_OLDER)
		r->older = 0;
}

/* r may be x too: the depths the deeper, the sets the union */
static void av_join(unsigned want, struct aval *r, const struct aval *x)
{
	if ((want & AV_HI) && x->hi > r->hi)
		r->hi = x->hi;
	if ((want & AV_CD) && x->cd > r->cd)
		r->cd = x->cd;
	if (want & AV_PM)
		r->pm |= x->pm;
	if (want & AV_PMW)
		r->pmw |= x->pmw;
	if (want & AV_SRC) {
		r->src.mask |= x->src.mask;
		r->src.fresh |= x->src.fresh;
	}
	if (want & AV_PTR) {
		r->ptr.mask |= x->ptr.mask;
		r->ptr.local |= x->ptr.local;
		if (!r->ptr.name)
			r->ptr.name = x->ptr.name;
	}
	if (want & AV_OLDER)
		r->older |= x->older;
}

/* join the answers of the part e (NULL: no part, no memory) into r */
static void av_add(struct esc *s, const struct node *e, unsigned want, struct aval *r)
{
	struct aval x;

	if (!want || !e)
		return;
	aval(s, e, want, &x);
	av_join(want, r, &x);
}

/* the whole answers as its part e does */
static void av_through(struct esc *s, const struct node *e, unsigned want, struct aval *r)
{
	if (want)
		aval(s, e, want, r);
}

/* The memory &x points into: x's variable, or what a pointer or slice on
 * the way refers to. */
static void av_addr(struct esc *s, const struct node *x, struct aval *r)
{
	while (x->kind == N_FIELD && x->field.base->ty && x->field.base->ty->kind != TY_PTR)
		x = x->field.base;
	if (x->kind == N_IDENT)
		r->src = av_var(x);
	else if (x->kind == N_FIELD && x->field.base->ty)
		aval(s, x->field.base, AV_SRC, r);
	else if (x->kind == N_INDEX && x->index.base->ty->kind != TY_MAP)
		aval(s, x->index.base, AV_SRC, r);
	else if (x->kind == N_UNARY && x->unary.op == T_STAR)
		aval(s, x->unary.operand, AV_SRC, r);
	else
		r->src = v_made;
}

struct vsrc av_var(const struct node *e)
{
	struct vsrc r = v_made;

	if (e->sym && e->sym->kind == SYM_VAR) {
		r.mask = e->sym->dmask | e->sym->vmask;
		r.fresh = e->sym->vfresh;
	}
	return r;
}

/* y, a local the expression being collected reads (reach_vars, escape.c) */
static void note_read(struct esc *s, struct sym *y)
{
	if (s->nvars == s->cvars) {
		int c = s->cvars ? 2 * s->cvars : 16;
		struct sym **v = arena_alloc(s->a, c * sizeof *v);

		if (s->nvars)
			memcpy(v, s->vars, s->nvars * sizeof *v);
		s->vars = v;
		s->cvars = c;
	}
	s->vars[s->nvars++] = y;
}

static void av_ident(struct esc *s, const struct node *e, unsigned want, struct aval *r)
{
	struct sym *y = e->sym;
	int var = y && y->kind == SYM_VAR;

	if (want & AV_HI) /* a function: static, no context */
		r->hi = var ? y->pool : y && y->kind == SYM_FN ? -1 : s->depth;
	if (want & AV_LO)
		r->lo = var ? y->pool : -1;
	if (want & AV_CD)
		r->cd = var ? y->cpool - 1 : -1;
	if (want & AV_PM) {
		r->pm = var ? y->dmask : 0;
		if (var && s && s->collecting)
			note_read(s, y);
	}
	if (want & AV_PMW)
		r->pmw = var ? y->wmask : 0;
	if (want & AV_SRC)
		r->src = av_var(e);
	if (want & AV_PTR) {
		r->ptr.mask = var ? y->psrc : 0;
		r->ptr.local = var ? y->local_ptr : 0;
		r->ptr.name = NULL;
	}
	if (want & AV_OLDER) {
		r->older = !(y && y->kind == SYM_FN);
		if (r->older)
			set_older(s, y);
	}
}

/* p.f, a[i], a[i..j]: part of what the base reaches */
static void av_part(struct esc *s, const struct node *base, unsigned want, struct aval *r)
{
	/* a read of C memory held in G memory is C memory; reads of memory
	 * hold no local addresses */
	av_none(want & (AV_CD | AV_PTR), r);
	av_through(s, base, want & (AV_HI | AV_PM | AV_PMW | AV_SRC | AV_OLDER), r);
}

static void av_unary(struct esc *s, const struct node *e, unsigned want, struct aval *r)
{
	const struct node *op = e->unary.operand, *x;
	int amp = e->unary.op == T_AMP, star = e->unary.op == T_STAR;

	if (want & AV_HI) { /* *p: as a field through p, nothing deeper than p */
		if (star)
			av_through(s, op, AV_HI, r);
		else
			r->hi = s->depth;
	}
	if (want & AV_LO) /* *l of a fresh list l := list[T]{...} (or list(xs)): made where l is; *p: unknown */
		r->lo = star && op->ty && op->ty->kind == TY_PTR && op->ty->list ? backing_depth(s, op) : -1;
	av_none(want & AV_CD, r);
	av_through(s, op, want & (AV_PM | AV_OLDER), r);
	if (want & AV_PMW) {
		if (!amp) {
			av_through(s, op, AV_PMW, r);
		} else { /* &x.f, &a[i].f: writable through x / a */
			for (x = op; x->kind == N_FIELD && x->field.base->ty && x->field.base->ty->kind != TY_PTR;
			     x = x->field.base) {
			}
			r->pmw = 0;
			if (x->kind == N_INDEX)
				av_through(s, x->index.base, AV_PMW, r);
			else if (x->kind == N_FIELD && x->field.base->ty)
				av_through(s, x->field.base, AV_PMW, r);
			else if (x->kind == N_IDENT)
				av_through(s, x, AV_PMW, r);
		}
	}
	if (want & AV_SRC) {
		if (amp && !is_alloc(op)) {
			av_addr(s, op, r);
		} else {
			av_through(s, op, AV_SRC, r);
			if (amp)
				r->src.fresh = 1;
		}
	}
	if (want & AV_PTR) {
		av_none(AV_PTR, r);
		if (!amp || is_alloc(op))
			return; /* &S{...}, &E.V: arena memory */
		for (x = op; x->kind == N_FIELD && x->field.base->ty->kind != TY_PTR;)
			x = x->field.base;
		if (x->kind == N_IDENT) {
			r->ptr.local = 1; /* &x, &x.f: the stack */
			r->ptr.name = x->ident.name;
		} else if (x->kind == N_FIELD) { /* &p.f */
			av_through(s, x->field.base, AV_PTR, r);
		} else if (x->kind == N_UNARY && x->unary.op == T_STAR) { /* &*p */
			av_through(s, x->unary.operand, AV_PTR, r);
		} /* &a[i]: arena memory */
	}
}

/* if and match expressions: one of the arms gives the value */
static void av_cond(struct esc *s, const struct node *e, unsigned want, struct aval *r)
{
	const struct node *then = e->if_.then, *els = e->if_.els;
	unsigned one = want & (AV_HI | AV_CD | AV_SRC | AV_PTR);
	unsigned sets = want & (AV_PM | AV_PMW);

	/* a branch that leaves gives nothing */
	if (leaves(then) || leaves(els)) {
		av_through(s, leaves(then) ? els : then, one, r);
	} else {
		av_through(s, then, one, r);
		av_add(s, els, one, r);
	}
	/* quirk: with both branches leaving, the sets take neither */
	av_none(sets, r);
	if (!leaves(then))
		av_add(s, then, sets, r);
	if (!leaves(els))
		av_add(s, els, sets, r);
	/* quirk: older takes both, leaving or not */
	if (want & AV_OLDER) {
		av_through(s, then, AV_OLDER, r);
		av_add(s, els, AV_OLDER, r);
	}
}

static void av_or(struct esc *s, const struct node *e, unsigned want, struct aval *r)
{
	unsigned all = want & (AV_CD | AV_PM | AV_PMW | AV_SRC | AV_PTR | AV_OLDER);

	/* quirk: hi is the current pool, not the two joined */
	/* quirk: a value that leaves is joined too */
	av_through(s, e->or_.expr, all, r);
	av_add(s, e->or_.value, all, r);
}

static void av_match(struct esc *s, const struct node *e, unsigned want, struct aval *r)
{
	const struct node *a;
	unsigned arms = want & (AV_CD | AV_PM | AV_PMW | AV_SRC | AV_PTR);

	/* quirk: hi is the current pool, not the arms joined */
	/* quirk: older isn't followed (oblind) */
	av_none(arms, r);
	for (a = e->match.arms; a; a = a->next)
		if (!leaves(a->arm.body))
			av_add(s, a->arm.body, arms, r);
}

/* the receiver's and the arguments' answers, joined into r */
static void av_args(struct esc *s, const struct node *e, unsigned want, struct aval *r)
{
	const struct node *x;
	int i;

	av_none(want, r);
	if (e->call.callee->kind == N_FIELD)
		av_add(s, e->call.callee->field.base, want, r);
	for (i = 0; (x = call_arg(e, i)); i++)
		av_add(s, x, want, r);
}

static void av_call(struct esc *s, const struct node *e, unsigned want, struct aval *r)
{
	const struct node *callee = e->call.callee, *args = e->call.args, *x;
	enum call_kind k = call_kind(e);
	struct aval t;
	struct fsum fs;
	int i, refs;

	if (want & AV_HI) {
		switch (k) {
		case CK_LIFT:
			r->hi = s->depth > 0 ? s->depth - 1 : 0;
			break;
		case CK_TAKEPOP: /* the list's own */
			av_through(s, callee->field.base, AV_HI, r);
			break;
		case CK_BIND: /* its context: the pointer, or a copy in the current arena */
			if (bind_by_ptr(e))
				av_through(s, args->next, AV_HI, r);
			else
				r->hi = s->depth;
			break;
		case CK_CVIEW:
		case CK_CONV_VIEW: /* like string(p) */
			aval(s, args, AV_CD, &t);
			r->hi = t.cd;
			break;
		case CK_ERROR: /* an Error holds its message (or is e) */
			for (x = args; x->next; x = x->next)
				;
			av_through(s, x, AV_HI, r);
			break;
		case CK_PLAIN: case CK_CSTR: case CK_CONV_COPY:
			r->hi = s->depth;
			break;
		}
	}
	if (want & AV_LO)
		r->lo = -1; /* anything computed */
	if (want & AV_CD) {
		if (k == CK_CSTR) { /* the bytes of a string or slice */
			aval(s, callee->field.base, AV_HI, &t);
			r->cd = t.hi;
		} else {
			r->cd = -1; /* C memory */
		}
	}
	if (want & AV_PM) { /* a result may refer to any argument, or to the receiver (s.trim()) */
		if (k == CK_CONV_COPY && e->ty == &ty_string)
			r->pm = 0;
		else
			av_args(s, e, AV_PM, r);
	}
	if (want & AV_PMW)
		av_args(s, e, AV_PMW, r);
	if (want & AV_SRC) {
		if (k == CK_BIND) { /* the context's data; a copy is made here */
			av_through(s, args->next, AV_SRC, r);
			r->src.fresh |= !bind_by_ptr(e);
		} else if (callee->sym && callee->sym->kind == SYM_FN && callee->sym->rcopy && e->ty &&
		           plain_type(e->ty)) { /* a copy out of an owner's entry: new memory, nobody's data */
			r->src.mask = 0;
			r->src.fresh = 1;
		} else {
			aval(s, e, AV_PM, &t);
			r->src.mask = t.pm;
			r->src.fresh = 1;
		}
	}
	if (want & AV_PTR) {
		av_none(AV_PTR, r);
		if (k == CK_LIFT || (k == CK_BIND && bind_by_ptr(e))) {
			av_through(s, k == CK_LIFT ? args : args->next, AV_PTR, r);
		} else if (call_sum(e, &fs) && fs.rets) {
			for (i = 0; (x = call_arg(e, i)); i++)
				if (fs.rets & pbit(i))
					av_add(s, x, AV_PTR, r);
		}
	}
	if (want & AV_OLDER) {
		if (callee->kind == N_FIELD && callee->field.base->ty)
			aval(s, callee->field.base, AV_OLDER, &t);
		for (i = 0, refs = 0; (x = call_arg(e, i)); i++)
			if (x->ty && esc_refs(x->ty))
				refs = 1;
		for (i = 0; (x = call_arg(e, i)); i++)
			aval(s, x, AV_OLDER, &t);
		r->older = !(made_call(e) && !refs);
	}
}

/* S{...}, [...], map{...}: made of their parts */
static void av_lit(struct esc *s, const struct node *e, unsigned want, struct aval *r)
{
	const struct node *x;
	struct aval t;
	unsigned sets = want & (AV_PM | AV_PMW | AV_OLDER);

	av_none(want & (AV_CD | AV_PTR | AV_PM | AV_PMW | AV_SRC | AV_OLDER), r);
	if (e->kind == N_SLIT) {
		/* quirk: a struct literal's src isn't fresh by itself (a struct is a value) */
		if (want & AV_HI)
			r->hi = -1;
		for (x = e->slit.inits; x; x = x->next)
			av_add(s, x->finit.value, want & (AV_HI | AV_SRC | AV_PM | AV_PMW | AV_OLDER), r);
	} else if (e->kind == N_ALIT) { /* a new array of the elements */
		/* quirk (and N_MLIT): hi is the current pool, where it is allocated */
		if (want & AV_HI)
			r->hi = s->depth;
		for (x = e->alit.elems; x; x = x->next)
			av_add(s, x, sets | (want & AV_SRC), r);
		if (want & AV_SRC)
			r->src.fresh = 1;
	} else {
		if (want & AV_HI)
			r->hi = s->depth;
		for (x = e->mlit.keys; x; x = x->next)
			av_add(s, x, sets, r);
		for (x = e->mlit.vals; x; x = x->next)
			av_add(s, x, sets, r);
		if (want & AV_SRC) {
			aval(s, e, AV_PM, &t);
			r->src.mask = t.pm;
			r->src.fresh = 1;
		}
	}
}

void aval(struct esc *s, const struct node *e, unsigned want, struct aval *r)
{
	struct aval t;

	/* what the type, or the expression being a copy, settles by itself */
	if ((want & AV_HI) && (!e->ty || !esc_region(e->ty))) {
		r->hi = -1;
		want &= ~(unsigned)AV_HI;
	}
	if ((want & AV_HI) && e->copy) {
		r->hi = s->depth; /* copied out of a map into the current arena */
		want &= ~(unsigned)AV_HI;
	}
	if ((want & AV_PMW) && e->ty && !esc_refs(e->ty)) {
		r->pmw = 0;
		want &= ~(unsigned)AV_PMW;
	}
	if ((want & AV_OLDER) && (!e->ty || !esc_refs(e->ty))) {
		r->older = 0;
		want &= ~(unsigned)AV_OLDER;
	}
	if (want & AV_SRC) {
		aval(s, e, AV_HI, &t);
		if (t.hi < 0) { /* static */
			av_none(AV_SRC, r);
			want &= ~(unsigned)AV_SRC;
		} else if (e->copy) { /* copied out of a map: new memory, with the map's pointers */
			struct node c = *e;

			c.copy = 0;
			aval(s, &c, AV_SRC, r);
			r->src.fresh = 1;
			want &= ~(unsigned)AV_SRC;
		}
	}
	if (!want)
		return;
	av_unknown(s, want, r);
	switch (e->kind) {
	case N_STR:
	case N_NONE:
		av_none(want, r);
		if (want & AV_LO)
			r->lo = -1;
		if (want & AV_SRC) /* (the gate above has it static already) */
			r->src.fresh = 1;
		break;
	case N_IDENT:
		av_ident(s, e, want, r);
		break;
	case N_FIELD:
		if (e->field.base->ty) { /* through a pointer: memory holds nothing deeper */
			av_part(s, e->field.base, want, r);
			if (want & AV_LO) { /* p.f: known only for a fresh p := &S{...} */
				if (e->field.base->ty->kind == TY_PTR)
					r->lo = backing_depth(s, e->field.base);
				else
					av_through(s, e->field.base, AV_LO, r);
			}
		} else { /* C.x, Enum.V: no memory */
			av_none(want & (AV_CD | AV_PM | AV_PMW | AV_PTR | AV_OLDER), r);
			/* quirk: yet hi and src take it as made here */
			if (want & AV_LO)
				r->lo = -1;
			if (want & AV_SRC)
				r->src = v_made;
		}
		break;
	case N_INDEX:
		av_part(s, e->index.base, want, r);
		if (want & AV_LO)
			r->lo = backing_depth(s, e->index.base);
		break;
	case N_SLICE:
		av_part(s, e->slice.base, want, r);
		if (want & AV_LO)
			r->lo = backing_depth(s, e->slice.base);
		break;
	case N_WRAP:
		av_none(want & AV_LO, r);
		if (want & AV_LO)
			r->lo = -1;
		av_through(s, e->unary.operand, want & (AV_ALL & ~AV_LO), r);
		break;
	case N_PROP:
		if (want & AV_LO)
			r->lo = -1;
		/* quirk: hi is the current pool */
		av_through(s, e->unary.operand, want & (AV_CD | AV_PM | AV_PMW | AV_SRC | AV_PTR | AV_OLDER), r);
		break;
	case N_PCAST:
		if (want & AV_LO)
			r->lo = -1;
		if (want & AV_HI) { /* &T as an interface: as deep as the pointer; &T(p) from &void: C memory */
			if (e->ty->kind == TY_IFACE)
				av_through(s, e->unary.operand, AV_HI, r);
			else
				r->hi = -1;
		}
		av_through(s, e->unary.operand, want & (AV_CD | AV_PM | AV_PMW | AV_PTR | AV_OLDER), r);
		if (want & AV_SRC) { /* quirk: fresh, where the others pass src through */
			aval(s, e, AV_PM, &t);
			r->src.mask = t.pm;
			r->src.fresh = 1;
		}
		break;
	case N_UNARY:
		av_unary(s, e, want, r);
		break;
	case N_COND:
		if (want & AV_LO)
			r->lo = -1;
		av_cond(s, e, want, r);
		break;
	case N_OR:
		if (want & AV_LO)
			r->lo = -1;
		av_or(s, e, want, r);
		break;
	case N_MATCH:
		if (want & AV_LO)
			r->lo = -1;
		av_match(s, e, want, r);
		break;
	case N_CALL:
		av_call(s, e, want, r);
		break;
	case N_SLIT:
	case N_ALIT:
	case N_MLIT:
		if (want & AV_LO)
			r->lo = -1;
		av_lit(s, e, want, r);
		break;
	case N_BINARY: /* concatenation: new */
		av_none(want & (AV_CD | AV_PM | AV_PMW | AV_PTR), r);
		if (want & AV_LO)
			r->lo = -1;
		if (want & AV_SRC) {
			r->src.mask = 0;
			r->src.fresh = 1;
		}
		/* quirk: older isn't followed (oblind) */
		break;
	case NK_SCALAR:
	case NK_TEXT:
		/* quirk: hi is the current pool */
		av_none(want & (AV_CD | AV_PM | AV_PMW | AV_PTR | AV_OLDER), r);
		if (want & AV_LO)
			r->lo = -1;
		if (want & AV_SRC) {
			r->src.mask = 0;
			r->src.fresh = 1;
		}
		break;
	case NK_DECL:
	case NK_STMT: /* no value: an arm that leaves, asked all the same */
		av_none(want & (AV_CD | AV_PM | AV_PMW | AV_PTR), r);
		if (want & AV_LO)
			r->lo = -1;
		if (want & AV_SRC) {
			r->src.mask = 0;
			r->src.fresh = 1;
		}
		break;
	}
	if ((want & AV_OLDER) && r->older < 0) {
		set_oblind(s);
		r->older = 1;
	}
}

/* ---- the questions, one at a time ---- */

/* How long the storage of a place lives (-1: unknown, assume forever). */
int storage_depth(const struct esc *s, const struct node *p)
{
	struct aval r;

	aval((struct esc *)s, p, AV_LO, &r); /* (AV_LO alone: nothing written to s) */
	return r.lo;
}

/* A C pointer (&C.char) may point into G memory: s.cstr() and b.cptr()
 * return the bytes of a string or slice. How deep that memory may live, or
 * -1 for C memory. Followed through local variables, not through memory:
 * a cstr() pointer stored in a field is the program's claim, like any C
 * pointer. */
int cdepth(const struct esc *s, const struct node *p)
{
	struct aval r;

	aval((struct esc *)s, p, AV_CD, &r);
	return r.cd;
}

/* How deep the data of value e may live. */
int vdepth(const struct esc *s, const struct node *e)
{
	struct aval r;

	aval((struct esc *)s, e, AV_HI, &r);
	return r.hi;
}

/* How deep the elements of slice e may live (a literal's backing array may
 * be younger than its elements). */
int elem_depth(const struct esc *s, const struct node *e)
{
	const struct node *x;
	int m = -1, k;

	if (e->kind != N_ALIT)
		return vdepth(s, e);
	for (x = e->alit.elems; x; x = x->next)
		if ((k = vdepth(s, x)) > m)
			m = k;
	return m;
}

/* Which parameters' writable memory e may reach: as pmask, but nothing
 * comes through values without references (strings, numbers), and a call's
 * result only through its arguments that have them (sym->wmask). */
uint64_t pmask_w(const struct node *e)
{
	struct aval r;

	if (!e)
		return 0;
	aval(NULL, e, AV_PMW, &r);
	return r.pmw;
}

/* Which parameters' memory the references in e may reach (sym->dmask of the
 * variables it reads; fresh values reach none). */
uint64_t pmask(const struct node *e)
{
	struct aval r;

	if (!e)
		return 0;
	aval(NULL, e, AV_PM, &r);
	return r.pm;
}

/* Where the data of value e may come from (for values that live at least as
 * long as the function's entry arena: vdepth(e) <= 0). */
void vsrc_of(const struct esc *s, const struct node *e, struct vsrc *v)
{
	struct aval r;

	if (!e) {
		v->mask = 0;
		v->fresh = 0;
		return;
	}
	aval((struct esc *)s, e, AV_SRC, &r);
	*v = r.src;
}

/* Where the elements of slice e come from (a literal: just its elements). */
void elem_src(const struct esc *s, const struct node *e, struct vsrc *r)
{
	const struct node *x;
	struct vsrc t;

	if (e->kind != N_ALIT) {
		vsrc_of(s, e, r);
		return;
	}
	r->mask = 0;
	r->fresh = 0;
	for (x = e->alit.elems; x; x = x->next) {
		vsrc_of(s, x, &t);
		r->mask |= t.mask;
		r->fresh |= t.fresh;
	}
}

/* Where a pointer value e may come from. */
void ptr_src(const struct node *e, struct src *p)
{
	struct aval r;

	aval(NULL, e, AV_PTR, &r);
	*p = r.ptr;
}

/* The finer rule 23 (INVARIANTS section 6): which locals hold something older than themselves. A
 * local made for itself (oknown, not older) holds memory of its own pool and nothing else; then what a
 * callee stores through it is judged by the depth of its own memory. older_of says whether the value e,
 * going into some storage, may refer to memory that was not made new for it: any variable that holds
 * references (its memory is now reachable from two places: it counts as older too, which is why the
 * walk marks it here), a call's result (but for a function that makes its result from arguments with no
 * references), anything the walk doesn't know. A literal is as old as what it is made of. */
int older_of(struct esc *s, const struct node *e)
{
	struct aval r;

	if (!e)
		return 0;
	aval(s, e, AV_OLDER, &r);
	return r.older;
}
