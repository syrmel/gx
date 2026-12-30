/* The escape pass, growth (SPEC 9.6 and gxc -a): where memory is allocated
 * in an arena that grows, which loops allocate on every iteration (the
 * warning), what a `noalloc` function allocates, and the allocation
 * report. Not about memory safety: INVARIANTS section 8 lists its errors
 * as `other`. */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "esc_int.h"
#include "kinds.h"

/* May a function of type ft used as a value allocate in its caller's arena
 * (fail: only when it fails)? Any of them may be the one called. */
static int type_allocs(const struct type *ft, int fail)
{
	const struct sym *y;

	for (y = all_fns; y; y = y->allnext)
		if (((y->addr_taken && fn_has_type(y->decl, ft, 0)) || (y->bound && fn_has_type(y->decl, ft, 1))) &&
		    (fail ? y->fail_allocs : y->allocs))
			return 1;
	for (y = all_methods; y; y = y->next)
		if (y->bound && fn_has_type(y->decl, ft, 1) && (fail ? y->fail_allocs : y->allocs))
			return 1;
	return 0;
}

/* Could this call (of a G function, or through a function value) allocate in
 * the caller's arena in a loop of the callee's? */
static int call_grows(const struct node *call)
{
	const struct sym *y = call->call.callee->sym;

	int bound;

	if (y && y->kind == SYM_FN)
		return y->grows;
	if (is_fn_value_call(call) && (y = known_callee(call, &bound)))
		return y->grows;
	if (is_fn_value_call(call)) {
		for (y = all_fns; y; y = y->allnext)
			if (((y->addr_taken && fn_has_type(y->decl, call->call.callee->ty, 0)) ||
			     (y->bound && fn_has_type(y->decl, call->call.callee->ty, 1))) && y->grows)
				return 1;
		for (y = all_methods; y; y = y->next)
			if (y->bound && fn_has_type(y->decl, call->call.callee->ty, 1) && y->grows)
				return 1;
	}
	return 0;
}

/* Does this call of a G function, or through a function value, allocate in
 * the caller's arena (fail: only when it fails)? */
static int call_allocs(const struct node *call, int fail)
{
	const struct sym *y = call->call.callee->sym;

	int bound;

	if (y && y->kind == SYM_FN)
		return fail ? y->fail_allocs : y->allocs;
	if (is_fn_value_call(call) && (y = known_callee(call, &bound)))
		return fail ? y->fail_allocs : y->allocs;
	if (is_fn_value_call(call))
		return type_allocs(call->call.callee->ty, fail);
	return 0;
}

/* Arenas that grow: memory allocated outside every pool in main lives until
 * exit, in a task until the task ends. A loop there that allocates on every
 * iteration grows without bound, so it gets a warning. Only loops without a
 * bound count (for { }, for cond { }, ranges to neither a constant nor a
 * length): one over a collection makes garbage in proportion to memory
 * already held. But a loop inside one that counts repeats with it, so an
 * allocation counts toward the innermost loop around it that counts (and
 * the warning is there: one per loop).
 *
 * An allocation that can't come round to a loop's next iteration doesn't
 * count toward it: one in a block that ends by leaving the loop (return,
 * panic, exit; break leaves only the innermost loop) with no other break or
 * continue out of the block (block_exit). Its arguments are such a block for
 * error(...) when it fails, panic(...) and assert's message.
 *
 * What a function makes in its caller's arena is summarised, to the fixpoint
 * with the other summaries: sym->allocs when it may return normally after,
 * sym->fail_allocs when only on the way to return error(...); made on the
 * way to panic or exit, it is in neither. A caller's f() or { block } counts
 * f's fail_allocs as made in the block, so `or { continue }` repeats them
 * and `or { break }` doesn't; f()? and return f() pass them on. A call
 * through a function value may call any function of its type used as a
 * value. What push / extend store is kept, not garbage: their argument
 * doesn't count, nor what a variable that is pushed is bound to. */

/* A constant, or a length (memory already held), give or take constants. */
static int is_bound(const struct node *e)
{
	if (e->kind == N_BINARY && (e->bin.op == T_PLUS || e->bin.op == T_MINUS))
		return is_bound(e->bin.lhs) && is_bound(e->bin.rhs);
	return e->kind == N_INT || (e->kind == N_IDENT && e->sym && e->sym->kind == SYM_CONST) ||
	       (e->kind == N_FIELD && strcmp(e->field.name, "len") == 0);
}

/* A constant (give or take constants): not a length. */
static int is_const_bound(const struct node *e)
{
	if (e->kind == N_BINARY && (e->bin.op == T_PLUS || e->bin.op == T_MINUS || e->bin.op == T_STAR))
		return is_const_bound(e->bin.lhs) && is_const_bound(e->bin.rhs);
	return e->kind == N_INT || (e->kind == N_IDENT && e->sym && e->sym->kind == SYM_CONST);
}

int unbounded(const struct node *n)
{
	return !n->for_.coll && !(n->for_.hi && is_bound(n->for_.hi));
}

/* e without the or { } / ? / ?T wrapping around what made it */
const struct node *unwrapped(const struct node *e)
{
	while (e->kind == N_OR || e->kind == N_PROP || e->kind == N_WRAP)
		e = e->kind == N_OR ? e->or_.expr : e->unary.operand;
	return e;
}

/* Does e itself (not its operands) allocate in the current arena? */
static int allocates(const struct esc *s, const struct node *e)
{
	const struct node *callee;
	const struct sym *y;

	if (e->copy) /* out of a map: m[k], m[k].name, a loop's v */
		return esc_region(e->ty);
	switch (e->kind) {
	case N_ALIT:
		return !e->alit.rodata; /* else static data (the checker's mark_rodata) */
	case N_INTERP:
	case N_MLIT:
		return 1;
	case N_BINARY:
		return e->bin.op == T_PLUS && e->ty == &ty_string;
	case N_ASSIGN:
		return e->bin.op == T_ADD_ASSIGN && e->bin.lhs->ty == &ty_string;
	case N_UNARY:
		return e->unary.op == T_AMP && is_alloc(e->unary.operand);
	case N_CALL:
		if (is_builtin_call(e, "error") || is_builtin_call(e, "panic"))
			return 0; /* the message is the argument's (made where it is) */
		callee = e->call.callee;
		y = callee->sym;
		if ((y && y->kind == SYM_FN) || is_fn_value_call(e))
			return call_allocs(e, 0);
		if (y && y->kind != SYM_BUILTIN && y->kind != SYM_TYPE)
			return 0; /* C functions: C memory */
		if (!y && callee->kind == N_FIELD && callee->field.base->ty) {
			const struct type *bt = callee->field.base->ty;
			const char *m = callee->field.name;

			if (bt == &ty_string && (strcmp(m, "trim") == 0 || strcmp(m, "bytes") == 0))
				return 0; /* a view of the string */
			if (bt->kind == TY_SLICE && (strcmp(m, "take") == 0 || strcmp(m, "pop") == 0))
				return 0; /* a list's own storage, or an element of it */
			if ((bt->kind == TY_MAP || bt->kind == TY_CHAN) && (strcmp(m, "get") == 0 || strcmp(m, "recv") == 0 || strcmp(m, "recv_for") == 0))
				return is_owned(bt->elem); /* copied out: only strings and slices are */
		}
		return e->ty && esc_region(e->ty) && vdepth(s, e) >= 0; /* builtins and conversions that copy */
	case N_BLOCK: case N_LET: case N_INCDEC: case N_IF: case N_FOR: case N_RETURN: case N_BREAK:
	case N_CONTINUE: case N_DEFER: case N_POOL: case N_GROUP: case N_SPAWN: case N_MATCH: case N_ARM:
	case N_SELECT: case N_IDENT: case N_STR: case N_NONE: case N_INDEX: case N_SLICE: case N_FIELD:
	case N_PROP: case N_OR: case N_SLIT: case N_FMT: case N_COND: case N_WRAP: case N_PCAST:
	case NK_DECL: case NK_SCALAR:
		break;
	}
	return 0;
}

/* Where a function allocates in its caller's arena, once the summaries are
 * final (the report walk): for gxc -a, noalloc and hovers. */
static void note_site(struct esc *s, const struct node *e, int kept)
{
	struct asite **p;

	if (!s->report || !s->fn || s->dying || s->depth > 0)
		return;
	for (p = &s->fn->asites; *p && (*p)->at != e; p = &(*p)->next)
		;
	if (*p)
		return;
	*p = arena_alloc(s->a, sizeof **p);
	(*p)->at = e;
	(*p)->failing = s->failing;
	(*p)->loop = s->nloops > 0;
	(*p)->kept = kept;
	(*p)->next = NULL;
}

/* An allocation at e in the current arena (outside every pool): the summary,
 * and the innermost loop around it that counts and that it doesn't leave. */
void record_alloc(struct esc *s, const struct node *e)
{
	int *f, k, repeats = 0, grower = e->kind == N_CALL && !s->failing && call_grows(e);

	if (s->depth > 0)
		return;
	for (k = 0; k < s->nloops; k++)
		repeats |= !s->loops[k].left;
	if (s->fn && !s->dying) {
		f = s->failing ? &s->fn->fail_allocs : &s->fn->allocs;
		if (!*f) {
			*f = 1;
			s->changed = 1;
		}
		if (!s->failing && (repeats || grower) && !s->fn->grows) { /* its input decides how much */
			s->fn->grows = 1;
			s->changed = 1;
		}
		note_site(s, e, 0);
	}
	for (k = s->nloops - 1; k >= 0; k--) {
		/* left on the way, or bounded: one further out may repeat it. But a
		 * constant doesn't bound a call that allocates in a loop of its own:
		 * g(m) in for i in 0..200 makes 200 times what m's size decides. (A
		 * loop over a collection or to a length makes what the program
		 * already holds decides, as before.) */
		if (s->loops[k].left || !(s->loops[k].counts || (grower && s->loops[k].fixed)))
			continue;
		if (!s->loops[k].site)
			s->loops[k].site = e;
		return;
	}
}

/* Is e (part of) the value k, which is pushed: k itself, or a value in the
 * literal k builds (xs.push(S{name: f(x)}), xs.push([a, b]))? */
static int kept_in(const struct node *k, const struct node *e)
{
	const struct node *x;

	if (!k)
		return 0;
	if (k == e)
		return 1;
	switch (k->kind) {
	case N_WRAP:
		return kept_in(k->unary.operand, e);
	case N_COND:
		return kept_in(k->if_.then, e) || kept_in(k->if_.els, e);
	case N_SLIT:
		for (x = k->slit.inits; x; x = x->next)
			if (kept_in(x->finit.value, e))
				return 1;
		return 0;
	case N_ALIT:
		for (x = k->alit.elems; x; x = x->next)
			if (kept_in(x, e))
				return 1;
		return 0;
	case N_UNARY: /* &S{...}: pushed pointers keep what they point at */
		return k->unary.op == T_AMP && kept_in(k->unary.operand, e);
	case N_MATCH: case N_IDENT: case N_STR: case N_NONE: case N_BINARY: case N_CALL: case N_INDEX:
	case N_SLICE: case N_FIELD: case N_PROP: case N_OR: case N_MLIT: case N_PCAST: case NK_DECL:
	case NK_STMT: case NK_SCALAR: case NK_TEXT:
		break;
	}
	return 0;
}

void note_alloc(struct esc *s, const struct node *e)
{
	if (e == s->scratch || !allocates(s, e))
		return;
	if (!kept_in(s->kept, e))
		record_alloc(s, e);
	else
		note_site(s, e, 1); /* pushed: kept, not garbage, but made here all the same */
}

void push_loop(struct esc *s, const struct node *n, int counts)
{
	if (s->nloops == (int)(sizeof s->loops / sizeof s->loops[0]))
		cerr(s->c, n, E2021, "loops nested more than %d deep", (int)(sizeof s->loops / sizeof s->loops[0]));
	s->loops[s->nloops].n = n;
	s->loops[s->nloops].counts = counts;
	s->loops[s->nloops].site = NULL;
	s->loops[s->nloops].left = 0;
	s->loops[s->nloops].fixed = n->kind == N_FOR && !n->for_.coll && n->for_.hi && is_const_bound(n->for_.hi);
	s->nloops++;
}

/* Does n hold a break or continue that isn't inside a loop of its own? */
static int jumps(const struct node *n)
{
	const struct node *x;

	if (!n)
		return 0;
	switch (n->kind) {
	case N_BREAK:
	case N_CONTINUE:
		return 1;
	case N_FOR: /* the body's own jumps are its loop's; cond, lo, hi and coll are walked once */
		return jumps(n->for_.cond) || jumps(n->for_.lo) || jumps(n->for_.hi) || jumps(n->for_.coll);
	case N_BLOCK:
		for (x = n->block.stmts; x; x = x->next)
			if (jumps(x))
				return 1;
		return 0;
	case N_MATCH:
	case N_SELECT:
		if (jumps(n->match.expr))
			return 1;
		for (x = n->match.arms; x; x = x->next)
			if (jumps(x->arm.body))
				return 1;
		return 0;
	case N_IF:
	case N_COND:
		return jumps(n->if_.cond) || jumps(n->if_.then) || jumps(n->if_.els);
	case N_OR:
		return jumps(n->or_.expr) || jumps(n->or_.block);
	case N_LET:
		return jumps(n->let.value);
	case N_ASSIGN:
	case N_BINARY:
		return jumps(n->bin.lhs) || jumps(n->bin.rhs);
	case N_INCDEC:
	case N_UNARY:
	case N_PROP:
	case N_WRAP:
	case N_PCAST:
		return jumps(n->unary.operand);
	case N_RETURN:
		return jumps(n->return_.value);
	case N_DEFER: /* a deferred statement can't leave */
		return 0;
	case N_POOL:
	case N_GROUP:
		return jumps(n->pool_.body);
	case N_CALL:
		if (jumps(n->call.callee))
			return 1;
		for (x = n->call.args; x; x = x->next)
			if (jumps(x))
				return 1;
		return 0;
	case N_INDEX:
		return jumps(n->index.base) || jumps(n->index.index);
	case N_SLICE:
		return jumps(n->slice.base) || jumps(n->slice.lo) || jumps(n->slice.hi);
	case N_FIELD:
		return jumps(n->field.base);
	case N_INTERP:
		for (x = n->interp.parts; x; x = x->next)
			if (jumps(x))
				return 1;
		return 0;
	case N_FMT:
		return jumps(n->fmt.expr);
	case N_SLIT:
		for (x = n->slit.inits; x; x = x->next)
			if (jumps(x->finit.value))
				return 1;
		return 0;
	case N_ALIT:
		for (x = n->alit.elems; x; x = x->next)
			if (jumps(x))
				return 1;
		return 0;
	case N_MLIT:
		for (x = n->mlit.keys; x; x = x->next)
			if (jumps(x))
				return 1;
		for (x = n->mlit.vals; x; x = x->next)
			if (jumps(x))
				return 1;
		return 0;
	case N_SPAWN: case N_ARM: case N_IDENT: case N_STR: case N_NONE: case NK_DECL: case NK_SCALAR:
		break;
	}
	return 0;
}

/* How block b ends, if every way through it leaves: its last statement is a
 * return (EX_FAIL for return error(...)), panic or exit (EX_DIE), or a break
 * (EX_BREAK: the innermost loop only), and nothing before it (nor in the
 * returned value) breaks or continues out of b. Otherwise EX_NONE: what b
 * makes may come round again. */
int block_exit(const struct node *b)
{
	const struct node *x, *last = NULL;

	if (!b || b->kind != N_BLOCK)
		return EX_NONE;
	for (x = b->block.stmts; x; x = x->next) {
		if (last && jumps(last))
			return EX_NONE;
		last = x;
	}
	if (!last)
		return EX_NONE;
	switch (last->kind) {
	case N_BREAK:
		return EX_BREAK;
	case N_RETURN:
		if (jumps(last))
			return EX_NONE;
		return last->return_.value && last->return_.value->ty == &ty_error ? EX_FAIL : EX_RETURN;
	case N_CALL:
		if ((is_builtin_call(last, "panic") || is_builtin_call(last, "exit")) && !jumps(last))
			return EX_DIE;
		return EX_NONE;
	case N_BLOCK: case N_LET: case N_ASSIGN: case N_INCDEC: case N_IF: case N_FOR: case N_CONTINUE:
	case N_DEFER: case N_POOL: case N_GROUP: case N_SPAWN: case N_MATCH: case N_ARM: case N_SELECT:
	case N_IDENT: case N_STR: case N_NONE: case N_UNARY: case N_BINARY: case N_INDEX: case N_SLICE:
	case N_FIELD: case N_PROP: case N_OR: case N_SLIT: case N_ALIT: case N_MLIT: case N_COND:
	case N_WRAP: case N_PCAST: case NK_DECL: case NK_SCALAR: case NK_TEXT:
		break;
	}
	return EX_NONE;
}

/* Entering (by 1) or leaving (by -1) a block that ends as ex says. */
void block_ends(struct esc *s, int ex, int by)
{
	int k;

	switch (ex) {
	case EX_RETURN:
	case EX_FAIL:
	case EX_DIE:
		for (k = 0; k < s->nloops; k++)
			s->loops[k].left += by;
		s->failing += ex == EX_FAIL ? by : 0;
		s->dying += ex == EX_DIE ? by : 0;
		break;
	case EX_BREAK:
		if (s->nloops > 0)
			s->loops[s->nloops - 1].left += by;
		break;
	default:
		break;
	}
}

/* Does e (an f() whose failure is being handled, or an if expression of such
 * calls) make anything in this arena when it fails? */
int fails_allocating(const struct node *e)
{
	if (!e)
		return 0;
	if (e->kind == N_COND)
		return fails_allocating(e->if_.then) || fails_allocating(e->if_.els);
	if (e->kind != N_CALL || is_builtin_call(e, "error"))
		return 0;
	if ((e->call.callee->sym && e->call.callee->sym->kind == SYM_FN) || is_fn_value_call(e))
		return call_allocs(e, 1);
	return 0;
}

/* What e makes when it fails, passed on to this function's caller (f()?, return f()) */
void pass_failure(struct esc *s, const struct node *e)
{
	if (s->depth > 0 || !fails_allocating(e))
		return;
	block_ends(s, EX_FAIL, 1);
	record_alloc(s, e);
	block_ends(s, EX_FAIL, -1);
}

static int is_main(const struct node *fn)
{
	return !fn->fn.recv && !(fn->line >> LINE_SHIFT) && strcmp(fn->fn.name, "main") == 0;
}

/* After walking loop n: the warning, if it allocated (e: the first allocation). */
void loop_warn(const struct esc *s, const struct node *n, const struct node *e)
{
	char what[96];

	if (!s->report || !e || !s->fn || !(is_main(s->fnode) || s->fn->spawned))
		return;
	esc_what(e, what, sizeof what);
	cwarn(n, W1004, "this loop allocates in %s on every iteration (%s, line %d), which is freed only %s: "
	      "write pool before the loop's { (or wrap its body in pool { }); lift() what must outlive an iteration",
	      s->fn->spawned && !is_main(s->fnode) ? "the task's arena" : "the program's arena", what,
	      src_line(e->line), s->fn->spawned && !is_main(s->fnode) ? "when the task ends" : "at exit");
}

/* What allocates at e (an allocation site), in a few words. */
void esc_what(const struct node *e, char *what, size_t size)
{
	const struct node *callee;

	if (e->copy && e->kind == N_INDEX)
		snprintf(what, size, "a map read that copies the value");
	else if (e->copy && e->kind == N_FIELD)
		snprintf(what, size, "a copy of .%.40s out of a map entry", e->field.name);
	else if (e->copy && e->kind == N_IDENT)
		snprintf(what, size, "a copy of '%.40s' out of the map", e->ident.name);
	else if (e->copy)
		snprintf(what, size, "a copy out of a map entry");
	else switch (e->kind) {
	case N_INTERP: snprintf(what, size, "an interpolation"); break;
	case N_ALIT: snprintf(what, size, e->alit.list ? "a list literal" : "a slice literal"); break;
	case N_MLIT: snprintf(what, size, "a map literal"); break;
	case N_BINARY:
	case N_ASSIGN: snprintf(what, size, "a concatenation"); break;
	case N_UNARY: snprintf(what, size, "&T{...}"); break;
	case N_BLOCK: case N_LET: case N_INCDEC: case N_IF: case N_FOR: case N_RETURN: case N_BREAK:
	case N_CONTINUE: case N_DEFER: case N_POOL: case N_GROUP: case N_SPAWN: case N_MATCH: case N_ARM:
	case N_SELECT: case N_IDENT: case N_STR: case N_NONE: case N_CALL: case N_INDEX: case N_SLICE:
	case N_FIELD: case N_PROP: case N_OR: case N_SLIT: case N_FMT: case N_COND: case N_WRAP:
	case N_PCAST: case NK_DECL: case NK_SCALAR:
		callee = e->call.callee;
		snprintf(what, size, "%s()%s",
		         callee->kind == N_FIELD ? callee->field.name : callee->sym ? callee->sym->name : "a call",
		         fails_allocating(e) && !call_allocs(e, 0) ? " when it fails" :
		         call_grows(e) ? ", which allocates in a loop of its own" : "");
	}
}

/* noalloc fn: after its report walk, nothing it does may allocate in its
 * caller's arena (its own pools may). */
void esc_noalloc(struct esc *s, struct node *fn)
{
	const struct asite *a = fn->sym->asites;
	char what[96];

	if (!fn->fn.noalloc || !a)
		return;
	esc_what(a->at, what, sizeof what);
	cnote(fn, "%s is declared noalloc here", fn->fn.name);
	cerr(s->c, a->at, E2022, "%s allocates in its caller's arena%s (%s), but is declared noalloc: make it in a pool { } "
	     "inside, or drop noalloc", fn->fn.name, a->failing ? " when it fails" : "", what);
}

void alloc_report(FILE *o, const struct node *root)
{
	const struct node *n;
	const struct asite *a;
	char what[96];

	for (n = root->root.items; n; n = n->next) {
		const struct sym *y = n->sym;
		int fails = 0, ok = 0;

		if (n->kind != N_FN || !n->fn.body || n->fn.generic || !y || !is_mainfile(n))
			continue;
		for (a = y->asites; a; a = a->next)
			*(a->failing ? &fails : &ok) = 1;
		fprintf(o, "%s:%d: ", src_name(n->line), src_line(n->line));
		if (n->fn.recv)
			fprintf(o, "(%s) ", n->fn.recv->ty ? n->fn.recv->ty->name : "?");
		fprintf(o, "%s%s", n->fn.name, n->fn.noalloc ? " (noalloc)" : "");
		if (!y->asites)
			fprintf(o, ": allocates nothing in %s\n", is_main(n) ? "the program's arena" : "its caller's arena");
		else
			fprintf(o, ": allocates in %s%s\n", is_main(n) ? "the program's arena" : "its caller's arena",
			        ok ? "" : ", only when it fails");
		for (a = y->asites; a; a = a->next) {
			esc_what(a->at, what, sizeof what);
			fprintf(o, "%s:%d:%d:\t%s%s%s%s\n", src_name(a->at->line), src_line(a->at->line), a->at->col, what,
			        a->failing && ok ? " (when it fails)" : "", a->kept ? ", kept (pushed)" : "",
			        a->loop ? ", in a loop" : "");
		}
	}
}
