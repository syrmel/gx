/* Pass 3 of the checker: escape checking for pools, tasks and local
 * addresses, on the typed AST.
 *
 * This file is the J core (INVARIANTS section 6: a store of v into memory
 * reached through p needs hi(v) <= lo(p)): depths, homes, stores,
 * and the walk that drives the rest. The other concerns are one file
 * each: esc_call.c (what a call does to its arguments), esc_sum.c (what a function may do with its parameters: the
 * summaries), esc_excl.c (exclusivity, K, section 7), esc_wait.c (what
 * may wait: nowait), esc_grow.c (growth and noalloc). What they share is
 * declared in esc_int.h. */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "esc_int.h"
#include "kinds.h"

/* GXC_MUTATE=n (testing the tests, tests/mutate.sh): the escape error
 * numbered n below is not reported and the walk goes on, as if that rule
 * were missing (GXC_MUTATE=all: none is); gxc -P and the sanitizers must then catch what it let by. */
int muted(int id)
{
	static int m = -1;

	if (m < 0) {
		const char *v = getenv("GXC_MUTATE");

		m = !v ? 0 : strcmp(v, "all") == 0 ? -2 : atoi(v);
	}
	return m == id || m == -2;
}

/* Pools: escape checking (after typing).
 * Region values (strings, slices, structs holding them) may point into an
 * arena. Depths: -1 = static or unknown (lives forever), 0 = the arena the
 * function was entered with, k = the k-th enclosing pool. vdepth(v) is how
 * deep v's data may live; storage_depth(p) how long place p lives. Storing v
 * into p requires vdepth(v) <= storage_depth(p).
 * A function "stores through its arguments" (sym->stores, per parameter) if it may write a
 * non-static region value into memory its caller can see (through a pointer,
 * or into a slice it did not create). What it stores there is recorded too:
 * data of other parameters (sym->ssrc) or data it makes itself (sym->sfresh).
 * At a call inside a pool, memory from outside the pool may be given for a
 * parameter stored through only if everything stored there outlives it: no
 * data the callee makes (that is the pool's), and arguments at least as old
 * (lift(s), or values made outside). Summaries are computed to a fixpoint
 * first; then a second walk reports errors.
 * Pointers to structs (&S{...} allocates in the current arena) are region
 * values too. Memory at depth d only ever holds values of depth <= d, so a
 * field read through a pointer is as deep as the pointer.
 *
 * Local addresses: &x points at the stack. Such a pointer may live only in
 * local variables and call arguments, never in memory (fields, elements,
 * literals) and never in a return value, so a stack address can't outlive
 * its variable. Per function, keeps/rets record which pointer parameters it
 * may store or return; a local address can't be passed to a kept parameter,
 * and the result of a call is as local as the arguments it may return. */

static void esc_stmt(struct esc *s, struct node *n);

static void esc_expr(struct esc *s, struct node *n);

int is_fresh(const struct sym *y)
{
	return y && y->kind == SYM_VAR && y->fresh && !y->reassigned && !y->addr_taken;
}

/* a list's own methods (on *l): they change its length */
int list_m(const char *m)
{
	return !strcmp(m, "pop") || !strcmp(m, "insert") || !strcmp(m, "clear") || !strcmp(m, "take");
}

/* Does what a reference of type t refers to hold references of its own (a
 * pointer to a struct with a pointer, list, slice or map in it; a list,
 * slice or map of such)? Strings don't count: nothing is stored through
 * one. */
int holds_refs(const struct type *t)
{
	if (is_ptropt(t))
		t = t->elem;
	if (t->kind == TY_PTR && t->list)
		return t->elem->elem && esc_refs(t->elem->elem);
	if (t->kind == TY_MAP)
		return (t->elem && esc_refs(t->elem)) || (t->key && esc_refs(t->key));
	if (t->kind == TY_PTR || t->kind == TY_SLICE || t->kind == TY_CHAN)
		return t->elem && esc_refs(t->elem);
	return 0;
}

/* What a callee could reach through argument a. */
int own_depth(const struct esc *s, const struct node *a)
{
	if (a->kind == N_UNARY && a->unary.op == T_AMP) {
		const struct node *x = a->unary.operand;

		/* the callee may also store into whatever x refers to, which may be older */
		if (x->ty && esc_refs(x->ty))
			return -1;
		return storage_depth(s, x);
	}
	if (a->ty->kind == TY_SLICE || a->ty->kind == TY_MAP || a->ty->kind == TY_CHAN || is_sptr(a->ty))
		return backing_depth(s, a);
	return -1; /* a function or interface value's context: unknown */
}

/* How old the memory may be that a callee stores into through argument a
 * (-1: unknown, as old as can be). Not only a's own: an into or keep
 * parameter lets the callee store through whatever a holds (w.n.name = s),
 * and memory holds what is as old or older (a struct made in the pool,
 * holding a pointer from outside it). So where what a refers to holds
 * references, nothing is known (rule 23 is this, for a made in the pool). */
int ref_depth(const struct esc *s, const struct node *a)
{
	if (a->ty && holds_refs(a->ty)) {
		const struct sym *y = a->kind == N_IDENT ? a->sym : NULL;

		/* the finer rule 23: a local of this pool that holds only what was made for it, and that nothing
		 * else reaches, holds nothing older than itself: its own depth is the depth of all it reaches */
		if (y && y->kind == SYM_VAR && y->oknown && !y->older && y->pool > 0 && !(s->fn && s->fn->oblind))
			return own_depth(s, a);
		/* (not a literal written as the argument: nothing marks it older when a keep argument can be
		 * stored into it, as a local is marked, so f(&T{}, outer) let old memory be reached from it) */
		return -1;
	}
	return own_depth(s, a);
}

int is_builtin_call(const struct node *e, const char *name)
{
	const struct sym *y = e->call.callee->sym;

	return y && y->kind == SYM_BUILTIN && strcmp(y->name, name) == 0;
}

/* print("...${x}..."): the text is made in print's scratch arena, reused by
 * the next print (emit_print_interp), so it isn't growth; its parts can be */
static int is_print_interp(const struct node *e)
{
	const struct sym *y = e->call.callee->sym;

	return y && y->kind == SYM_BUILTIN && strstr(y->name, "print") && e->call.args &&
	       e->call.args->kind == N_INTERP;
}

void mark_cpool(struct esc *s, struct sym *y, const struct node *v)
{
	int d = cdepth(s, v) + 1;

	if (y && y->kind == SYM_VAR && d > y->cpool) {
		y->cpool = d;
		s->changed = 1;
	}
}

void place_name(const struct node *p, char *buf, size_t n)
{
	for (;;) {
		if (p->kind == N_FIELD && p->field.base->ty && p->field.base->ty->kind != TY_PTR)
			p = p->field.base;
		else if (p->kind == N_INDEX)
			p = p->index.base;
		else if (p->kind == N_SLICE)
			p = p->slice.base;
		else
			break;
	}
	if (p->kind == N_UNARY && p->unary.op == T_STAR && p->unary.operand->kind == N_IDENT &&
	    p->unary.operand->ty && p->unary.operand->ty->kind == TY_PTR && p->unary.operand->ty->list)
		p = p->unary.operand; /* *l of a list l: the list */
	if (p->kind == N_IDENT)
		snprintf(buf, n, "'%s'", p->ident.name);
	else
		snprintf(buf, n, "memory behind a pointer");
}

/* place_name for "X is from outside the pool" at a call in the pool at
 * depth: a variable declared inside that pool isn't from outside it, what
 * it holds may be (m := map[string]&T{} made in the pool, given an older
 * pointer; n := f(w), a result that may be an argument's). Then buf says
 * so, and the result is 1: the caller's verb is "may be", not "is". */
int held_name(const struct node *p, int depth, char *buf, size_t n)
{
	const struct node *r = p;
	const char *how;
	char name[96];

	place_name(p, name, sizeof name);
	snprintf(buf, n, "%s", name);
	for (;;) {
		if (r->kind == N_FIELD && r->field.base->ty && r->field.base->ty->kind != TY_PTR)
			r = r->field.base;
		else if (r->kind == N_INDEX)
			r = r->index.base;
		else if (r->kind == N_SLICE)
			r = r->slice.base;
		else
			break;
	}
	if (r->kind == N_UNARY && r->unary.op == T_STAR && r->unary.operand->kind == N_IDENT)
		r = r->unary.operand;
	if (name[0] != '\'' || r->kind != N_IDENT || !r->sym || r->sym->kind != SYM_VAR || r->sym->pool < depth ||
	    depth <= 0 || !r->ty)
		return 0;
	how = r->ty->kind == TY_FN ? "is bound to" : r->ty->kind == TY_PTR && !r->ty->list ? "points at" : "holds";
	snprintf(buf, n, "what %s %s", name, how);
	return 1;
}

/* the function being walked may write memory reached through the
 * parameters in bits */
void mark_writes(struct esc *s, uint64_t bits)
{
	if (s->fn) {
		mark_bits(s, &s->fn->writes, bits);
	}
}

const struct vsrc v_made = {0, 1}; /* data the function makes, or not known */

/* where the function being walked first stores through each parameter in targets */
static void note_sites(struct esc *s, const struct node ***sites, uint64_t targets, const struct node *at)
{
	int i;

	if (!*sites)
		*sites = arena_alloc(s->a, 64 * sizeof **sites);
	for (i = 0; i < 64; i++)
		if ((targets & ((uint64_t)1 << i)) && !(*sites)[i])
			(*sites)[i] = at;
}

/* the function being walked may store the data v through the parameters in
 * targets, at node at */
void mark_stores(struct esc *s, uint64_t targets, const struct vsrc *v, const struct node *at)
{
	struct sym *f = s->fn;
	int i;

	if (!f || !targets || (!v->mask && !v->fresh))
		return;
	mark_bits(s, &f->stores, targets);
	if (v->fresh) {
		mark_bits(s, &f->sfresh, targets);
		note_sites(s, &f->sfat, targets, at);
	}
	if (!v->mask)
		return;
	note_sites(s, &f->sat, targets, at);
	if (!f->ssrc)
		f->ssrc = arena_alloc(s->a, 64 * sizeof *f->ssrc);
	for (i = 0; i < 64; i++)
		if (targets & ((uint64_t)1 << i))
			mark_bits(s, &f->ssrc[i], v->mask);
}

/* Whose memory a write to place may change: none for a variable or a field
 * of one held by value (the function's own), else what the path reaches. */
static uint64_t place_mask(const struct node *p)
{
	if (p->kind == N_IDENT)
		return 0;
	if (p->kind == N_FIELD && p->field.base->ty && p->field.base->ty->kind != TY_PTR)
		return place_mask(p->field.base);
	if (p->kind == N_FIELD || p->kind == N_INDEX) /* the memory the base refers to */
		return pmask_w(p->kind == N_FIELD ? p->field.base : p->index.base);
	return pmask_w(p->kind == N_UNARY ? p->unary.operand : p);
}

/* The part of place that holds it: x in x.f, x[i], x.f[i]..., else what the
 * path starts at (a call, a literal, an if). */
static const struct node *place_root(const struct node *p)
{
	for (;;) {
		if (p->kind == N_FIELD && p->field.base->ty)
			p = p->field.base;
		else if (p->kind == N_INDEX)
			p = p->index.base;
		else if (p->kind == N_SLICE)
			p = p->slice.base;
		else if (p->kind == N_UNARY && p->unary.op == T_STAR)
			p = p->unary.operand;
		else
			return p;
	}
}

/* The variable whose own memory place is in, if its path starts at one. */
struct sym *place_var(const struct node *p)
{
	p = place_root(p);
	return p->kind == N_IDENT && p->sym && p->sym->kind == SYM_VAR ? p->sym : NULL;
}

static void place_vars(struct esc *s, const struct node *p);

/* The locals linked with y (share), y among them: a ring through sym->ring,
 * NULL for a local linked with none. */
static struct sym *ring_next(const struct sym *y)
{
	return y->ring ? y->ring : (struct sym *)y;
}

/* a and b may reach the same memory from here on: one ring */
static void link_vars(struct esc *s, struct sym *a, struct sym *b)
{
	struct sym *x = a, *t;

	do
		x = ring_next(x);
	while (x != a && x != b);
	if (x == b)
		return; /* one already */
	t = ring_next(a); /* two rings: splice them */
	a->ring = ring_next(b);
	b->ring = t;
	s->changed = 1;
}

/* variable y now holds v's data too */
static void note_var(struct esc *s, struct sym *y, const struct vsrc *v)
{
	mark_bits(s, &y->vmask, v->mask);
	if (v->fresh && !y->vfresh) {
		y->vfresh = 1;
		s->changed = 1;
	}
}

/* v's data is stored into place: what the place's variable holds now
 * includes it, and, for a store into memory the variable refers to (not
 * x = v, which replaces x itself), what every local linked with it holds */
void note_store(struct esc *s, const struct node *place, const struct vsrc *v)
{
	struct sym *y, *x;
	int i;

	place_vars(s, place);
	for (i = 0; i < s->nvars; i++) {
		x = y = s->vars[i];
		do
			note_var(s, x, v);
		while (place->kind != N_IDENT && (x = ring_next(x)) != y);
	}
}

/* a callee stores v's data through argument a: the locals a reaches hold it */
void note_given(struct esc *s, const struct node *a, const struct vsrc *v)
{
	const struct node *p = a->kind == N_UNARY && a->unary.op == T_AMP ? a->unary.operand : a;
	struct sym *y, *x;
	int i;

	if (mkmuted("share"))
		return;
	place_vars(s, p);
	for (i = 0; i < s->nvars; i++) {
		x = y = s->vars[i];
		do
			note_var(s, x, v);
		while ((x = ring_next(x)) != y);
	}
}

uint64_t pbit(int i)
{
	return (uint64_t)1 << (i < 63 ? i : 63); /* later parameters share the last bit */
}

/* " ('x')": the local whose address e holds, or e itself if it is a name
 * (r says which; empty when neither is known) */
void local_name(const struct node *e, const struct src *r, char *buf, size_t n)
{
	char b[160];

	if (r->name)
		snprintf(buf, n, " ('%s')", r->name);
	else if (e->kind == N_IDENT) {
		place_name(e, b, sizeof b);
		snprintf(buf, n, " (%s)", b);
	} else
		buf[0] = 0;
}

/* return e, at depth 0 of the function being walked: e is memory this call
 * made in the arena it was called in (sym->rmade when every return is) */
static int made_result(const struct esc *s, const struct node *e)
{
	if (s->depth != 0 || !e->ty)
		return 0;
	if (e->kind == N_UNARY && e->unary.op == T_AMP)
		return is_alloc(e->unary.operand);
	if (e->kind == N_ALIT || e->kind == N_MLIT)
		return 1;
	if (e->kind == N_IDENT)
		return e->sym && e->sym->kind == SYM_VAR && e->sym->pool == 0 && (is_fresh(e->sym) || made_var(e->sym));
	return made_call(e);
}

/* e is data of no argument's: a read copied out of an owner (m[k], s[h].f),
 * a literal, or built of such, of a type that holds no references (strings,
 * numbers, enums of them). A failure made here (error(...)) counts when its
 * message is. What a function whose every return is so gives back is
 * nobody's data (sym->rcopy). */
static int plain_result(const struct esc *s, const struct node *e)
{
	const struct node *x;
	struct vsrc v;

	if (!e->ty || !plain_type(e->ty))
		return 0;
	if (e->copy)
		return 1;
	if (e->kind == N_CALL && is_builtin_call(e, "error")) {
		for (x = e->call.args; x; x = x->next)
			if (!plain_result(s, x))
				return 0;
		return 1;
	}
	vsrc_of(s, e, &v);
	return v.mask == 0;
}

/* &x's operand allocates: S{...} or Enum.Variant */
int is_alloc(const struct node *x)
{
	return x->kind == N_SLIT || (x->kind == N_FIELD && x->field.base->sym && x->field.base->sym->kind == SYM_TYPE);
}

/* The receiver (if any), then the arguments, with their parameter indexes. */
const struct node *call_arg(const struct node *call, int i)
{
	const struct node *callee = call->call.callee, *a = call->call.args;

	if (callee->kind == N_FIELD && callee->sym && callee->sym->kind == SYM_FN && callee->sym->decl->fn.recv) {
		if (i == 0)
			return callee->field.base;
		i--;
	} else if (callee->ty && callee->ty->kind == TY_FN) { /* through a function value: it first */
		if (i == 0)
			return callee;
		i--;
	}
	for (; a && i > 0; i--)
		a = a->next;
	return a;
}

/* spawn f(args) runs f as if in a new pool where the group is (depth gd + 1):
 * what the task can reach through its arguments must outlive the group, and
 * f may not store through them (its data dies with the task). */

/* (stage D), after the report walk: data the function makes is
 * stored only through its into parameters (sentence 2: it is made in the
 * caller's current arena, and what the parameter reaches may be older;
 * a caller learns it from the signature), and an into whose function
 * stores nothing it makes through it is warned of: mut is enough. */
void esc_into(struct esc *s, struct node *fn)
{
	const struct sym *y = fn->sym;
	const struct node *p, *at;
	uint64_t into = into_bits(fn), b, mut, keep = keep_bits(fn, &mut), kept;
	int i, j;

	if (!y || !fn->fn.body)
		return;
	kept = kept_or_returned(y, fn);
	for (i = 0, p = fn->fn.recv ? fn->fn.recv : fn->fn.params; p && i < 64;
	     p = p == fn->fn.recv ? fn->fn.params : p->next, i++) {
		b = pbit(i);
		/* (one read-only under the marks can't be stored through, whatever today's inference attributes
		 * to it: x := f(p) may hold p's data, but writes through x reach only what is x's own) */
		if ((y->sfresh & b) && !(into & b) && (p->param.is_mut || marks_exempt(p->ty) ||
		                                       mkmuted("intoro")) && !mkmuted("into")) {
			at = y->sfat && y->sfat[i] ? y->sfat[i] : p;
			cnote(p, "'%s' isn't into: declare it `%s` if %s may store what it makes there; its "
			      "callers then can't give it memory older than their arena (gx fix writes it)", p->param.name,
			      marks_decl(p, "into"), fn->fn.name);
			if (at->kind == N_CALL && at->call.callee->sym && at->call.callee->sym->kind == SYM_FN &&
			    at->call.callee->sym->decl && at->call.callee->sym->decl->fn.marks)
				cerr(s->c, at, E2023, "'%s' is given here to an into parameter of %s, which stores data it makes there: "
				     "that data lives in the caller's current arena, and what '%s' reaches may be older "
				     "(sentence 2)", p->param.name, at->call.callee->sym->name, p->param.name);
			if (at->kind == N_CALL && at->call.callee->ty && at->call.callee->ty->kind == TY_FN)
				cerr(s->c, at, E2024, "'%s' is given here to a call whose type stores data it makes there (into): that "
				     "data lives in the caller's current arena, and what '%s' reaches may be older (sentence 2)",
				     p->param.name, p->param.name);
			cerr(s->c, at, E2025, "%s stores data it makes through '%s' here: that data lives in its caller's current "
			     "arena, and what '%s' reaches may be older (sentence 2)", fn->fn.name, p->param.name,
			     p->param.name);
		}
		if ((kept & b) && !(keep & b) && !mkmuted("keep")) { /* stage D: what it keeps or returns, keep */
			for (j = 0, at = NULL; y->ssrc && y->sat && j < 64 && !at; j++)
				if (j != i && (y->ssrc[j] & b))
					at = y->sat[j];
			cnote(p, "'%s' isn't keep: declare it `%s` if %s may keep it past the call; its "
			      "callers then give it only what lives long enough (gx fix writes it)", p->param.name,
			      marks_decl(p, "keep"), fn->fn.name);
			cerr(s->c, at ? at : p, E2026, "%s %s '%s'%s: what it is given lives only for the call unless it is keep "
			     "(sentence 3)", fn->fn.name, at ? "stores data of" : "keeps", p->param.name,
			     at ? " here" : " past the call");
		}
		if ((keep & b) && !(kept & b) && !fn->fn.inst && !fn->fn.generic && !p->ty->param &&
		    !((y->addr_taken || y->bound) && !mkmuted("valwarn")) && !mkmuted("keepwarn"))
			cwarn_unneeded(p, W1005, "keep isn't needed on '%s': %s doesn't keep it past the call (what it returns "
			      "needs no mark)", p->param.name, fn->fn.name);
		/* TESTING 9: a mark nothing uses. Not of a type parameter (an instance may need it), nor on a
		 * function used as a value (its marks are its type's: a value it is assigned to, or one
		 * assigned to that, may need them) */
		if (!p->param.is_mut || fn->fn.inst || fn->fn.generic || !p->sym || !p->ty || p->ty->param ||
		    ((y->addr_taken || y->bound) && !mkmuted("valwarn")))
			continue;
		if (!p->sym->mut_used && !p->sym->modified && !p->sym->reassigned)
			cwarn_unneeded(p, W1006, "%s isn't needed on '%s': nothing here writes through it, reassigns it, or hands it "
			      "on where it could be written", p->param.is_into ? "into" : "mut", p->param.name);
		else if ((into & b) && !(y->sfresh & b) && !mkmuted("intowarn"))
			cwarn_unneeded(p, W1007, "into isn't needed on '%s': nothing %s makes is stored through it, so mut is enough",
			      p->param.name, fn->fn.name);
	}
}

int is_mainfile(const struct node *n)
{
	return !(n->line >> LINE_SHIFT);
}

static void esc_spawn(struct esc *s, struct node *n)
{
	struct node *call = n->defer_.body, *callee = call->call.callee;
	const struct node *x;
	int gd = n->aux, i;
	struct fsum fs;

	if (callee->kind == N_FIELD)
		esc_expr(s, callee->field.base);
	for (x = call->call.args; x; x = x->next)
		esc_expr(s, (struct node *)x);
	if (callee->sym && !callee->sym->spawned) {
		callee->sym->spawned = 1;
		s->changed = 1;
	}
	if (!call_sum(call, &fs))
		return;
	for (i = 0; (x = call_arg(call, i)); i++) /* what the task writes, the spawner does (parallel's rule) */
		if (fs.writes & pbit(i))
			mark_writes(s, pmask_w(x));
	/* a task is a call inside a pool placed at its taskgroup (depth gd + 1): what it stores through an
	 * argument is judged as a call's is, what it makes living there. Both walks: a store passed up is
	 * recorded in this function's summary. */
	s->task_pool = gd + 1;
	for (i = 0; (x = call_arg(call, i)); i++)
		if (fs.stores & pbit(i))
			esc_arg(s, call, &fs, callee->sym, i, x, gd + 1);
	s->task_pool = 0;
	if (!s->report)
		return;
	for (i = 0; (x = call_arg(call, i)); i++) {
		/* &y of a local is as old as y (rule 14 says which locals): vdepth takes an address as made here, which
		 * refused f(&y) inside a pool of the group even for a y declared outside it */
		int xd = x->kind == N_UNARY && x->unary.op == T_AMP && x->unary.operand->kind == N_IDENT && x->unary.operand->sym &&
		         x->unary.operand->sym->kind == SYM_VAR ? x->unary.operand->sym->pool : vdepth(s, x);

		struct store t = {.how = SH_TASK, .at = x, .site = call, .value = x, .vd = xd, .lo = gd, .v = v_made};

		if (!esc_region(x->ty)) /* (else: what it holds must outlive the group) */
			t.flags = SF_NOJUDGE;
		do_store(s, &t);
	}
}

static void esc_bind(struct esc *s, struct sym *y, const struct node *e);

/* y := e, or a binding to part of e: y holds what e refers to */
void older_bind(struct esc *s, struct sym *y, const struct node *e)
{
	if (!y || y->kind != SYM_VAR)
		return;
	if (!y->oknown) {
		y->oknown = 1;
		s->changed = 1;
	}
	if (y->type && esc_refs(y->type) && older_of(s, e))
		set_older(s, y);
}

/* adds the locals e's references may lead to (as pmask follows them) to s->vars */
static void reach_vars(struct esc *s, const struct node *e)
{
	struct aval r;

	s->collecting = 1;
	aval(s, e, AV_PM, &r);
	s->collecting = 0;
}

/* The locals whose memory place may be, left in s->vars: the one its path
 * starts at, or, where it starts at none (a literal, a call's result, an if),
 * every local it reaches. A store through such a place was recorded against
 * no local (hole 11). */
static void place_vars(struct esc *s, const struct node *p)
{
	const struct node *root = place_root(p);

	s->nvars = 0;
	if (root->kind == N_IDENT)
		reach_vars(s, root);
	else if (!mkmuted("carrier"))
		reach_vars(s, p);
}

/* v goes into the memory place reaches (hole 10). What a local reaches was
 * followed only where it was bound (y := v): after s.t = p, a store through
 * s.t was not known to reach p's memory. So: the locals on both sides are
 * linked in a ring (any of them may name the memory another writes), and,
 * for a store into memory place refers to (through: not x = v, which
 * replaces x itself), every local of the rings on place's side now reaches
 * what v does, as an earlier y := s must after s.t = v. What v reaches
 * gains nothing of place's: its memory was not written. The walk's fixpoint
 * closes the chains. A value with no reference to write through links
 * nothing. */
void share(struct esc *s, const struct node *place, const struct node *v, int through)
{
	uint64_t w;
	struct sym *x;
	int i, j, n;

	if (!place || !v || !v->ty || !esc_refs(v->ty) || mkmuted("share"))
		return;
	w = pmask_w(v); /* (not pmask: a number a call was given is no memory it gives back) */
	s->nvars = 0;
	reach_vars(s, place);
	n = s->nvars;
	reach_vars(s, v);
	for (i = 0; i < n; i++)
		for (j = n; j < s->nvars; j++)
			link_vars(s, s->vars[i], s->vars[j]);
	for (i = 0; through && i < n; i++) {
		x = s->vars[i];
		do {
			mark_bits(s, &x->dmask, w);
			mark_bits(s, &x->wmask, w);
		} while ((x = ring_next(x)) != s->vars[i]);
	}
}

/* the same for a local y that e is bound to, or a part of e (a loop's variable) */
static void share_bind(struct esc *s, struct sym *y, const struct node *e)
{
	int i;

	if (!y || y->kind != SYM_VAR || !y->type || !esc_refs(y->type) || !e || mkmuted("share"))
		return;
	s->nvars = 0;
	reach_vars(s, e);
	for (i = 0; i < s->nvars; i++)
		link_vars(s, y, s->vars[i]);
}

/* v is stored into place: the locals the place may be of hold it */
void older_into(struct esc *s, const struct node *place, const struct node *v)
{
	const struct node *p = place;
	int i;

	if (!v || !v->ty || !esc_refs(v->ty))
		return;
	if (p->kind == N_UNARY && p->unary.op == T_AMP)
		p = p->unary.operand;
	/* R2: a place that can't hold a reference gains nothing older (a builtin's or a callee's
	 * argument, rec.tags.push(t), is also recorded as stored into the others) */
	if (p->ty && !esc_refs(p->ty) && !mkmuted("heldhome"))
		return;
	if (!older_of(s, v))
		return;
	place_vars(s, p);
	for (i = 0; i < s->nvars; i++)
		set_older(s, s->vars[i]);
}

static void esc_list(struct esc *s, struct node *n)
{
	for (; n; n = n->next)
		esc_expr(s, n);
}

/* v is a literal's field or element: fresh memory, judged where the literal goes */
static void lit_store(struct esc *s, const struct node *v, const char *what)
{
	struct store t = {.how = SH_LIT, .flags = SF_NOJUDGE, .value = v, .what = what};

	do_store(s, &t);
}

static void esc_expr(struct esc *s, struct node *n)
{
	struct node *x;

	if (!n)
		return;
	if (n->kind == N_RETURN || n->kind == N_BREAK || n->kind == N_CONTINUE || /* an arm that leaves */
	    n->kind == N_GROUP || n->kind == N_SELECT) { /* taskgroup { } or { }, select { } or { } */
		esc_stmt(s, n);
		return;
	}
	note_alloc(s, n);
	switch (n->kind) {
	case N_CALL:
		if (is_builtin_call(n, "assert") && n->call.args->next) { /* the message: only on the way out */
			esc_expr(s, n->call.args);
			block_ends(s, EX_DIE, 1);
			esc_expr(s, n->call.args->next);
			block_ends(s, EX_DIE, -1);
			esc_call(s, n);
			break;
		}
		if ((is_builtin_call(n, "error") && n->ty == &ty_error) || is_builtin_call(n, "panic")) {
			/* its message is made only on failure, or on the way out */
			int ex = is_builtin_call(n, "panic") ? EX_DIE : EX_FAIL;

			block_ends(s, ex, 1);
			esc_list(s, n->call.args);
			block_ends(s, ex, -1);
			esc_call(s, n);
			break;
		}
		if (n->call.callee->kind == N_FIELD)
			esc_expr(s, n->call.callee->field.base);
		else if (n->call.callee->ty)
			esc_expr(s, n->call.callee); /* an expression of function type */
		if (!n->call.callee->sym && n->call.callee->kind == N_FIELD && n->call.callee->field.base->ty &&
		    n->call.callee->field.base->ty->kind == TY_SLICE &&
		    (strcmp(n->call.callee->field.name, "push") == 0 || strcmp(n->call.callee->field.name, "extend") == 0 ||
		     strcmp(n->call.callee->field.name, "insert") == 0)) {
			const struct node *v = unwrapped(n->call.callee->field.name[0] == 'i' ? n->call.args->next :
			                                 n->call.args);

			s->kept = v;
			if (v->kind == N_IDENT && v->sym && v->sym->kind == SYM_VAR && !v->sym->pushed) {
				v->sym->pushed = 1;
				s->changed = 1;
			}
		}
		if (is_print_interp(n))
			s->scratch = n->call.args;
		esc_list(s, n->call.args);
		s->kept = s->scratch = NULL;
		esc_call(s, n);
		break;
	case N_UNARY:
		if (n->unary.elem && s->report) {
			const struct node *r = n->unary.operand;

			while (r->kind == N_FIELD || r->kind == N_INDEX || (r->kind == N_UNARY && r->unary.op == T_STAR))
				r = r->kind == N_FIELD ? r->field.base : r->kind == N_INDEX ? r->index.base : r->unary.operand;
			if (r->kind == N_IDENT && r->sym && r->sym->amp_taken) /* (&l[i] of a list l: borrow.c's) */
				ecerr(16, s->c, n, E2030, "&%s[i]: '%s' has its address taken elsewhere, so the call could reach it and "
				     "grow it, leaving the pointer at the old elements", r->sym->name, r->sym->name);
		}
		esc_expr(s, n->unary.operand);
		break;
	case N_PROP:
		esc_expr(s, n->unary.operand);
		pass_failure(s, n->unary.operand); /* f()? */
		break;
	case N_WRAP:
		esc_expr(s, n->unary.operand);
		break;
	case N_PCAST:
		esc_expr(s, n->unary.operand);
		/* C may keep a &void long after a pool frees what it points to */
		if (s->depth > 0 && s->report && is_voidp(is_ptropt(n->ty) ? n->ty->elem : n->ty) &&
		    is_sptr(n->unary.operand->ty) && vdepth(s, n->unary.operand) > 0)
			ecerr(17, s->c, n, E2031, "a pointer into this pool can't become %s: C could keep it after the pool "
			     "frees it (allocate outside the pool)", n->ty->name);
		break;
	case N_BINARY:
		esc_expr(s, n->bin.lhs);
		esc_expr(s, n->bin.rhs);
		break;
	case N_INDEX:
		esc_expr(s, n->index.base);
		esc_expr(s, n->index.index);
		break;
	case N_SLICE:
		esc_expr(s, n->slice.base);
		esc_expr(s, n->slice.lo);
		esc_expr(s, n->slice.hi);
		break;
	case N_FIELD:
		esc_expr(s, n->field.base);
		break;
	case N_INTERP:
		esc_list(s, n->interp.parts);
		break;
	case N_FMT:
		esc_expr(s, n->fmt.expr);
		break;
	case N_COND:
		esc_expr(s, n->if_.cond);
		esc_expr(s, n->if_.then);
		esc_expr(s, n->if_.els);
		break;
	case N_SLIT:
		for (x = n->slit.inits; x; x = x->next) {
			esc_expr(s, x->finit.value);
			lit_store(s, x->finit.value, "a struct literal cannot hold");
		}
		break;
	case N_ALIT:
		esc_list(s, n->alit.elems);
		for (x = n->alit.elems; x; x = x->next)
			lit_store(s, x, "a slice literal cannot hold");
		break;
	case N_MLIT:
		esc_list(s, n->mlit.keys);
		esc_list(s, n->mlit.vals);
		for (x = n->mlit.vals; x; x = x->next)
			lit_store(s, x, "a map literal cannot hold");
		for (x = n->mlit.keys; x; x = x->next)
			lit_store(s, x, "a map literal cannot hold");
		break;
	case N_MATCH: /* as an expression: the value, then each arm's (its binding from the value) */
		esc_expr(s, n->match.expr);
		for (x = n->match.arms; x; x = x->next) {
			if (x->sym)
				esc_bind(s, x->sym, n->match.expr);
			esc_expr(s, x->arm.body);
		}
		break;
	case N_OR:
		esc_expr(s, n->or_.expr);
		if (n->sym) { /* err: made by the callee, or one of its arguments */
			mark_bits(s, &n->sym->dmask, pmask(n->or_.expr));
			note_var(s, n->sym, &v_made);
		}
		s->or_call = s->depth == 0 && fails_allocating(n->or_.expr) ? n->or_.expr : NULL;
		esc_stmt(s, n->or_.block); /* made there: f's allocations when it fails */
		s->or_call = NULL;
		break;
	case N_IDENT: case N_STR: case N_NONE: case NK_DECL: case NK_STMT: case NK_SCALAR:
		break;
	}
}

/* y := e: what y may refer to and hold */
static void esc_bind(struct esc *s, struct sym *y, const struct node *e)
{
	struct src r;
	struct vsrc v;

	mark_cpool(s, y, e);
	older_bind(s, y, e);
	mark_bits(s, &y->dmask, pmask(e));
	mark_bits(s, &y->wmask, pmask_w(e));
	ptr_src(e, &r);
	mark_bits(s, &y->psrc, r.mask);
	if (r.local && !y->local_ptr) {
		y->local_ptr = 1;
		s->changed = 1;
	}
	vsrc_of(s, e, &v);
	note_var(s, y, &v);
	share_bind(s, y, e);
}

/* n: lhs = rhs, or lhs op= rhs. With a pointer as a new map key, two stores:
 * the value's local check comes after the key's. */
static void assign_store(struct esc *s, struct node *n)
{
	const struct node *lhs = n->bin.lhs, *rhs = n->bin.rhs;
	int key = lhs->kind == N_INDEX && lhs->index.base->ty->kind == TY_MAP &&
	          lhs->index.base->ty->key->kind == TY_PTR; /* m[p] = v keeps p: a reference */
	struct store t = {.how = SH_ASSIGN, .at = n, .site = n, .place = lhs, .value = rhs};

	if (n->bin.op != T_ASSIGN)
		t.flags = SF_OP;
	if (key)
		t.flags |= SF_NOLOCAL;
	if (esc_region(lhs->ty) && !(in_map(lhs) && !has_ref(lhs->ty))) {
		if (n->bin.op == T_ASSIGN)
			vsrc_of(s, rhs, &t.v);
		else
			t.v = v_made; /* s += t: a new string */
		t.vd = n->bin.op == T_ASSIGN ? vdepth(s, rhs) : s->depth;
		t.lo = storage_depth(s, lhs);
		t.targets = pmask(lhs);
	} else {
		t.flags |= SF_NOJUDGE;
	}
	do_store(s, &t);
	if (key) {
		const struct node *k = lhs->index.index;
		struct store kt = {.how = SH_MAPKEY, .at = k, .site = k, .place = lhs, .value = k,
		                   .what = "a map key cannot be"};

		if (is_sptr(k->ty)) {
			vsrc_of(s, k, &kt.v);
			kt.vd = vdepth(s, k);
			kt.lo = storage_depth(s, lhs);
			kt.targets = pmask(lhs);
		} else {
			kt.flags = SF_NOJUDGE;
		}
		do_store(s, &kt);
		store_local(s, &t);
	}
}

static void esc_stmt(struct esc *s, struct node *n)
{
	struct node *x;
	struct src r;
	struct vsrc v;

	switch (n->kind) {
	case N_LET:
		if (n->sym && n->sym->pushed)
			s->kept = unwrapped(n->let.value);
		esc_expr(s, n->let.value);
		s->kept = NULL;
		esc_bind(s, n->sym, n->let.value);
		excl_alias(s, n->sym, n->let.value, "");
		break;
	case N_ASSIGN:
		note_alloc(s, n); /* s += t */
		esc_expr(s, n->bin.rhs);
		esc_expr(s, n->bin.lhs);
		if (s->niters && n->bin.lhs->kind == N_IDENT) /* stage E: x = v replaces x itself, */
			excl_change(s, n, n->bin.lhs->sym, "");            /* not what x names */
		else if (s->niters) /* stage E: m[k] = v inserts or overwrites (m changes); o.f = v replaces o.f */
			excl_change_expr(s, n, n->bin.lhs->kind == N_INDEX && n->bin.lhs->index.base->ty->kind == TY_MAP ?
			                 n->bin.lhs->index.base : n->bin.lhs);
		mark_writes(s, place_mask(n->bin.lhs));
		assign_store(s, n);
		break;
	case N_INCDEC:
		esc_expr(s, n->unary.operand);
		mark_writes(s, place_mask(n->unary.operand));
		break;
	case N_IF:
		esc_expr(s, n->if_.cond);
		if (n->if_.bind) { /* v: the option's value, as v := opt or { } binds it */
			esc_bind(s, n->if_.bind->sym, n->if_.cond);
			excl_alias(s, n->if_.bind->sym, n->if_.cond, "");
		}
		esc_stmt(s, n->if_.then);
		if (n->if_.els)
			esc_stmt(s, n->if_.els);
		break;
	case N_FOR: {
		int counts = s->depth == 0 && unbounded(n), pushed;
		const struct node *site;

		push_loop(s, n, counts);
		esc_expr(s, n->for_.cond); /* every iteration */
		site = s->loops[--s->nloops].site;
		esc_expr(s, n->for_.lo); /* once */
		esc_expr(s, n->for_.hi);
		esc_expr(s, n->for_.coll);
		if (n->for_.coll && n->sym) /* stage E: x names an element of xs */
			excl_alias(s, n->sym, n->for_.coll, "[]");
		if (n->for_.coll && n->sym) { /* x in xs: an element (map values are copies, but may hold pointers) */
			mark_bits(s, &n->sym->dmask, pmask(n->for_.coll));
			if (esc_refs(n->sym->type))
				mark_bits(s, &n->sym->wmask, pmask_w(n->for_.coll));
			older_bind(s, n->sym, n->for_.coll);
			if (n->for_.isym)
				older_bind(s, n->for_.isym, n->for_.coll);
			vsrc_of(s, n->for_.coll, &v);
			if (n->for_.coll->ty->kind == TY_MAP)
				v.fresh = 1; /* keys and values are copied out */
			note_var(s, n->sym, &v);
			if (n->for_.isym && n->for_.coll->ty->kind == TY_MAP) {
				mark_bits(s, &n->for_.isym->dmask, pmask(n->for_.coll));
				if (n->for_.isym->type && esc_refs(n->for_.isym->type)) /* a map's key */
					mark_bits(s, &n->for_.isym->wmask, pmask_w(n->for_.coll));
				note_var(s, n->for_.isym, &v);
				share_bind(s, n->for_.isym, n->for_.coll);
			}
			share_bind(s, n->sym, n->for_.coll);
		}
		push_loop(s, n, counts);
		s->loops[s->nloops - 1].site = site;
		pushed = 0;
		if (n->for_.coll && n->for_.coll->ty && (n->for_.coll->ty->kind == TY_MAP || n->for_.coll->ty->kind == TY_SLICE) &&
		    s->niters < 16 &&
		    path_of(n->for_.coll, &s->iters[s->niters].root, s->iters[s->niters].path, sizeof s->iters[0].path)) {
			s->iters[s->niters++].n = n; /* stage E: its body may not change it */
			pushed = 1;
		}
		esc_stmt(s, n->for_.body);
		s->niters -= pushed;
		site = s->loops[--s->nloops].site;
		loop_warn(s, n, site);
		break;
	}
	case N_RETURN:
		esc_expr(s, n->return_.value); /* returning copies out of pools */
		if (!n->return_.value)
			break;
		if (n->return_.value->ty && n->return_.value->ty->kind == TY_RESULT)
			pass_failure(s, n->return_.value); /* return f(): its failure is this function's */
		if (s->depth > 0 && has_sptr(n->return_.value->ty) && vdepth(s, n->return_.value) > 0 && s->report) {
			char nm[200];

			place_name(n->return_.value, nm, sizeof nm);
			ecerr(20, s->c, n->return_.value, E2034, "cannot return a pointer into this pool (%s): its memory is "
			     "freed when the pool ends (allocate outside the pool)", nm);
		}
		ptr_src(n->return_.value, &r);
		if (r.local && s->report) {
			char nm[200];

			local_name(n->return_.value, &r, nm, sizeof nm);
			ecerr(21, s->c, n->return_.value, E2035, "cannot return a pointer to a local variable%s: it dies with "
			     "the function (allocate with &T{...} instead)", nm);
		}
		if (s->fn)
			mark_bits(s, &s->fn->rets, r.mask);
		if (s->fn) { /* (rcopy: a result of plain data, none of it an argument's) */
			s->fn->rcopy_n++;
			if (!plain_result(s, n->return_.value))
				s->fn->rcopy_bad++;
			s->fn->rmade_n++;
			if (!made_result(s, n->return_.value))
				s->fn->rmade_bad++;
		}
		break;
	case N_DEFER:
		esc_stmt(s, n->defer_.body);
		break;
	case N_POOL:
		s->depth++;
		esc_stmt(s, n->pool_.body);
		s->depth--;
		break;
	case N_GROUP:
		esc_expr(s, n->pool_.timeout); /* taskgroup(timeout, grace): numbers */
		esc_expr(s, n->pool_.grace);
		esc_stmt(s, n->pool_.body);
		mark_wait(s, n, NULL, "the end of a taskgroup"); /* waits for its tasks */
		break;
	case N_SPAWN:
		esc_spawn(s, n);
		mark_wait(s, n, NULL, "spawn"); /* a schedule point (GX_SCHED_SEED yields there) */
		break;
	case N_SELECT: { /* each arm's operation (v := ch.recv() is its body's first statement), then body */
		int dflt = 0;

		for (x = n->match.arms; x; x = x->next) {
			const struct node *op = x->arm.pats;

			dflt |= x->arm.is_else == 1;
			if ((!op || op->kind == N_LET) && x->arm.body && x->arm.body->kind == N_BLOCK &&
			    x->arm.body->block.stmts && x->arm.body->block.stmts->kind == N_LET)
				op = x->arm.body->block.stmts->let.value; /* v := ch.recv(), its body's first statement */
			else if (op && op->kind == N_LET)
				op = op->let.value;
			while (op && (op->kind == N_OR || op->kind == N_PROP))
				op = op->kind == N_OR ? op->or_.expr : op->unary.operand;
			s->selop = op && op->kind == N_CALL ? op : NULL; /* waits as the select does, not alone */
			if (x->arm.pats && x->arm.pats->kind != N_LET)
				esc_expr(s, x->arm.pats);
			esc_stmt(s, x->arm.body);
			s->selop = NULL;
		}
		if (!dflt)
			mark_wait(s, n, NULL, "a select without default");
		break;
	}
	case N_MATCH:
		esc_expr(s, n->match.expr);
		for (x = n->match.arms; x; x = x->next) {
			if (x->sym) /* V(x): the variant's fields, from the matched value */
				esc_bind(s, x->sym, n->match.expr);
			esc_stmt(s, x->arm.body);
		}
		break;
	case N_BLOCK: {
		int ex = block_exit(n);
		const struct node *f = s->or_call, *nw = s->nowait;

		block_ends(s, ex, 1);
		s->or_call = NULL;
		if (f)
			record_alloc(s, f); /* f() or { this block }: what f made to fail */
		if (n->block.nowait && !s->nowait)
			s->nowait = n;
		for (x = n->block.stmts; x; x = x->next)
			esc_stmt(s, x);
		s->nowait = nw;
		block_ends(s, ex, -1);
		break;
	}
	case N_BREAK:
	case N_CONTINUE:
		break;
	default:
		esc_expr(s, n); /* calls, ? and or as statements */
		break;
	}
}

void esc_fn(struct esc *s, struct node *fn)
{
	struct node *p;
	int i = 0;

	s->fn = fn->sym;
	s->fnode = fn;
	s->nowait = fn->fn.nowait ? fn : NULL;
	s->depth = 0;
	s->nloops = 0;
	s->failing = 0;
	s->dying = 0;
	s->or_call = NULL;
	s->niters = 0;
	if (fn->fn.recv) {
		fn->fn.recv->sym->dmask |= pbit(i);
		fn->fn.recv->sym->wmask |= pbit(i);
		fn->fn.recv->sym->psrc |= pbit(i++);
	}
	/* added to, never reset (the receiver's too): a mut parameter assigned from another gains that
	 * one's bits, and a reset each pass would undo it, so the fixpoint (which
	 * walks every function until nothing changes) would never end */
	for (p = fn->fn.params; p; p = p->next) {
		p->sym->dmask |= pbit(i);
		p->sym->wmask |= esc_refs(p->ty) ? pbit(i) : 0; /* a string can't be written */
		p->sym->psrc |= pbit(i++);
		if ((p->ty->kind == TY_PTR || is_ptropt(p->ty)) && p->sym->cpool < 1)
			p->sym->cpool = 1; /* may be a caller's s.cstr(): memory of the entry arena */
	}
	fn->sym->rcopy_n = fn->sym->rcopy_bad = 0;
	fn->sym->rmade_n = fn->sym->rmade_bad = 0;
	esc_stmt(s, fn->fn.body);
	if ((fn->sym->rmade_n > 0 && !fn->sym->rmade_bad) != fn->sym->rmade) { /* (as rcopy below) */
		fn->sym->rmade = !fn->sym->rmade;
		s->changed = 1;
	}
	if ((fn->sym->rcopy_n > 0 && !fn->sym->rcopy_bad) != fn->sym->rcopy) { /* (a caller walked earlier read the old) */
		fn->sym->rcopy = !fn->sym->rcopy;
		s->changed = 1;
	}
}
