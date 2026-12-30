/* The one door for every store the checker sees (INVARIANTS, "Stores"): a value
 * put into memory, or given to something that may put it there. Three duties,
 * each of which a kind of store takes or is visibly excused from: what the
 * receiving locals now hold, the judgment J, and that no local's address gets
 * where it could outlive the local. */
#include <stdio.h>
#include <string.h>

#include "esc_int.h"
#include "kinds.h"

/* d, a depth, in words for a note: where memory lives (-1 unknown or older than any pool here, 0 the arena
 * this function was entered with, k the k-th pool around the point) */
static void home_words(const struct esc *s, int d, char *buf, size_t n)
{
	if (d < 0)
		snprintf(buf, n, "memory that may be older than any pool here");
	else if (d == 0)
		snprintf(buf, n, "the arena this function was entered with (level 0)");
	else
		snprintf(buf, n, "%s (level %d)", d == s->task_pool ? "the task's pool" : d == s->depth ? "this pool" : "an outer pool", d);
}

/* the judgment of an error of rule `rule`, with its two quantities: the home of the value stored and the
 * home of the place it is stored in (INVARIANTS section 6). Not when the rule is muted: a note waits for
 * the next error. */
static void home_note(const struct esc *s, int rule, const struct node *at, int vd, int lo)
{
	char v[96], p[96];

	if (muted(rule))
		return;
	home_words(s, vd, v, sizeof v);
	home_words(s, lo, p, sizeof p);
	cnote(at, "the value is in %s, the place it is stored in is in %s: a place must live at least as long as "
	      "what is stored in it%s", v, p,
	      s->task_pool ? " (a task runs as a call in a pool placed at its taskgroup: what it makes dies with it)" : "");
}

/* rule 23: the callee stores what (data it makes, or a parameter) through
 * parameter pi, marked mark, given own: memory of this pool that holds
 * references, which may be to older memory */
static void held_err(struct esc *s, const struct node *at, const char *callee, const char *what, const char *pi,
                     const char *mark, const char *own)
{
	ecerr(23, s->c, at, E2037, "%s stores %s through %s (%s), and so through what %s holds: that was made in "
	     "this pool, but a pointer, list, slice or map in it may be from outside the pool, where what is stored "
	     "would be freed first (sentence 2; a function called from the pool may do this: move the code into one)",
	     callee, what, pi, mark, own);
}

/* J, the one comparison (INVARIANTS section 6): v of depth hi = vd stored into memory of oldest home lo.
 * 1: fine here, either accepted (vd <= lo) or, where lo is unknown and v is no younger than this function's
 * arena, passed up: the callers decide, so it is recorded in this function's summary against the targets
 * (parameters of the place). 0: refused, for store_refuse to say how. */
static int judge(struct esc *s, int vd, int lo, uint64_t targets, const struct vsrc *v, const struct node *at)
{
	if (vd <= lo)
		return 1;
	if (lo < 0 && vd <= 0) {
		mark_stores(s, targets, v, at);
		return 1;
	}
	return 0;
}

/* how a store J refused is said: the matrix of INVARIANTS section 6, and the two stores with words of
 * their own (a map's new key, what a task is given) */
static void store_refuse(struct esc *s, struct store *st)
{
	const struct node *at = st->at;
	struct store_site *t = &st->msg;
	const char *name;
	char nm[96];

	if (st->how == SH_MAPKEY) {
		char kn[200], mn[200];

		place_name(st->value, kn, sizeof kn);
		place_name(st->place, mn, sizeof mn);
		ecerr(18, s->c, at, E2032, "map %s outlives the pool, but a new key (%s) points into the pool; "
		     "allocate the key outside the pool", mn, kn);
		return;
	}
	if (st->how == SH_TASK) {
		home_note(s, 13, at, st->vd, st->lo);
		ecerr(13, s->c, at, E2027, "this value is made in a pool inside the taskgroup, so the task could outlive it "
		     "(make it outside the pool%s)", has_sptr(st->value->ty) ? "" : ", or lift() it");
		return;
	}
	if (st->how == SH_ASSIGN || st->how == SH_PUSH || st->how == SH_EXTEND || st->how == SH_SLAB) { /* into a place */
		place_name(st->place, nm, sizeof nm);
		t->how = ST_DIRECT;
		t->vd = st->vd;
		t->lo = st->lo;
		t->fnval = st->place->ty->kind == TY_FN;
		t->ptr = has_sptr(st->place->ty) || st->place->ty->kind == TY_IFACE;
		t->name = nm;
	}
	name = t->name;

	if (t->how != ST_DIRECT && t->vd <= t->lo) { /* the place's own memory is old enough, what it holds may not be */
		if (!muted(23)) {
			char v[96], p[96];

			home_words(s, t->vd, v, sizeof v);
			home_words(s, t->lo, p, sizeof p);
			cnote(at, "the value is in %s and the place itself is in %s, old enough; but what the place holds may "
			      "be from memory older than any pool here, and the callee may store through that", v, p);
		}
		held_err(s, at, t->callee, t->how == ST_INTO ? "data it makes" : t->pj, t->pi,
		         t->how == ST_INTO ? "into" : t->marked ? "keep" : "it may", t->own);
		return;
	}
	home_note(s, t->how == ST_DIRECT ? t->fnval ? 1 : t->ptr ? 2 : t->vd == s->depth ? 3 : 4 :
	             t->how == ST_INTO ? 6 : t->ptr ? 7 : t->vd == s->depth ? 8 : 9, at, t->vd, t->lo);
	if (t->how == ST_INTO)
		ecerr(6, s->c, at, E2011, "%s stores data it makes through %s (into), and %s %s from outside the pool: "
		     "that data, made in the pool, would outlive it (sentence 2; keep such state in a cell or map, or "
		     "call it outside the pool, which keeps what the pool would have freed)", t->callee, t->pi, name, t->may ? "may be" : "is");
	else if (t->how == ST_DIRECT) {
		if (t->fnval)
			ecerr(1, s->c, at, E2003, "%s outlives this pool, but this function value is bound to memory of the pool "
			     "(a pointer allocated in it, or a copy bind made there); bind outside the pool", name);
		else if (t->ptr)
			ecerr(2, s->c, at, E2004, "%s outlives this pool, but this pointer's memory is freed with it; "
			     "allocate outside the pool", name);
		else if (t->vd == s->depth)
			ecerr(3, s->c, at, E2005, "%s outlives this pool, but the value was made inside it; store lift(...) instead, a copy "
			     "in the arena under the pool, kept until that is freed",
			     name);
		else
			ecerr(4, s->c, at, E2006, "%s outlives the pool this value comes from; lift() only copies one pool out",
			     name);
	} else if (t->ptr)
		ecerr(7, s->c, at, E2012, "%s may store %s through %s%s, and %s %s this pool, so this pointer's "
		     "memory must too: allocate it outside the pool", t->callee, t->pj, t->pi, t->marked ? " (keep)" : "",
		     name, t->may ? "may outlive" : "outlives");
	else if (t->vd == s->depth)
		ecerr(8, s->c, at, E2013, "%s may store %s through %s%s, and %s %s this pool, but this value was "
		     "made inside it: pass lift(...) instead, a copy in the arena under the pool, kept until that is "
		     "freed", t->callee, t->pj, t->pi, t->marked ? " (keep)" : "", name,
		     t->may ? "may outlive" : "outlives");
	else
		ecerr(9, s->c, at, E2014, "%s may store %s through %s%s, and %s %s the pool this value comes from; "
		     "lift() only copies one pool out", t->callee, t->pj, t->pi, t->marked ? " (keep)" : "", name,
		     t->may ? "may outlive" : "outlives");
}

/* A place inside a map value (m[k], m[k].f...): the map copies what it owns. */
int in_map(const struct node *p)
{
	while (p->kind == N_FIELD && p->field.base->ty && p->field.base->ty->kind != TY_PTR)
		p = p->field.base;
	return p->kind == N_INDEX && p->index.base->ty->kind == TY_MAP;
}

/* (a) what the locals now hold */
static void store_holds(struct esc *s, const struct store *t)
{
	struct sym *y;
	struct src r;

	switch (t->how) {
	case SH_HOLD: /* a builtin's or a callee's argument that may be stored through another */
		older_into(s, t->place, t->value);
		if (t->flags & SF_THROUGH)
			share(s, t->place, t->value, 1);
		if (t->flags & SF_GIVEN)
			note_given(s, t->place, &t->v);
		break;
	case SH_ASSIGN:
		if (!(t->flags & SF_OP)) {
			older_into(s, t->place, t->value);
			share(s, t->place, t->value, t->place->kind != N_IDENT);
		}
		if (!(t->flags & SF_NOJUDGE))
			note_store(s, t->place, &t->v);
		if (t->place->kind == N_IDENT && t->place->sym->kind == SYM_VAR) { /* x = v: x itself */
			y = t->place->sym;
			ptr_src(t->value, &r);
			mark_bits(s, &y->psrc, r.mask);
			mark_bits(s, &y->dmask, pmask(t->value));
			mark_bits(s, &y->wmask, pmask_w(t->value));
			mark_cpool(s, y, t->value);
		}
		break;
	case SH_MAPKEY:
		share(s, t->place, t->value, 1);
		break;
	case SH_PUSH: case SH_EXTEND: case SH_SLAB:
		if (!(t->flags & SF_NOJUDGE))
			note_store(s, t->place, &t->v);
		break;
	case SH_INTO: case SH_KEEP: case SH_KEPT: case SH_SORT: case SH_TASK: case SH_LIT:
		break; /* a callee's stores are SH_HOLD's; the rest write no memory a local names */
	}
}

/* (c) v is stored where it may outlive a local: a local's address can't be, and
 * what v holds of the parameters is kept */
void store_local(struct esc *s, struct store *t)
{
	const struct node *v = t->value;
	struct src r;
	char nm[200];
	int keep = 1;

	switch (t->how) {
	case SH_ASSIGN:
		ptr_src(v, &r);
		if (r.local && s->report) {
			local_name(v, &r, nm, sizeof nm);
			ecerr(19, s->c, v, E2033, "cannot assign a pointer to a local variable%s: it could outlive "
			     "the variable (allocate with &T{...} instead)", nm);
		}
		if (!(t->place->kind == N_IDENT && t->place->sym->kind == SYM_VAR) && s->fn &&
		    !(in_map(t->place) && !has_ref(t->place->ty)) && /* a map copies it in, */
		    !is_fresh(place_var(t->place))) /* and a local's own memory is followed where it goes */
			mark_bits(s, &s->fn->keeps, r.mask);
		break;
	case SH_EXTEND: case SH_LIT:
		/* v is a literal's field or element, or the elements extend copies: kept
		 * only as far as it holds references (has_ref: every pointer, maps, channels,
		 * functions, interfaces) that whatever holds the literal holds as they are.
		 * Strings and slices of plain data are kept or not where the literal itself
		 * is stored (through a parameter, ssrc), and not at all where it is copied in
		 * (a map or slab entry, a channel, extend's bytes). Before 0.22.0 every such
		 * field counted as kept: `s.add(T{f: p})` and `b.extend(p)` asked for
		 * `keep p`, and the marks cascaded. */
		if (v->ty && !has_ref(v->ty))
			return; /* no references, so no local address (&x is one) either */
		/* fall through */
	case SH_PUSH: case SH_MAPKEY: case SH_KEPT:
		/* onto a list of its own (fresh): kept only where that list goes, which note_store follows */
		if (t->how == SH_PUSH)
			keep = !is_fresh(place_var(t->place));
		ptr_src(v, &r);
		if (r.local && s->report)
			ecerr(5, s->c, v, E2010, "%s a pointer to a local variable: it could outlive the variable "
			     "(allocate with &T{...} instead)", t->what);
		if (s->fn && keep)
			mark_bits(s, &s->fn->keeps, r.mask);
		break;
	case SH_SLAB:
		ptr_src(v, &r);
		if (r.local && s->report) {
			local_name(v, &r, nm, sizeof nm);
			ecerr(19, s->c, v, E2017, "cannot store a pointer to a local variable%s in a slab: it could outlive "
			     "the variable (allocate with &T{...} instead)", nm);
		}
		break;
	case SH_TASK:
		ptr_src(v, &r);
		if (r.local && !addr_root(v)) {
			local_name(v, &r, nm, sizeof nm);
			ecerr(14, s->c, v, E2028, "a pointer to a local variable%s can't be given to a task (only &x of a "
			     "variable declared outside the taskgroup)", nm);
		}
		break;
	case SH_INTO: case SH_KEEP: case SH_SORT: case SH_HOLD:
		break; /* the callee's keeps say (SH_KEPT) */
	}
}

const char *store_list;

/* gxc -j: one line a store of the main file, as the report walk makes it:
 * FILE:LINE:COL HOW PLACE HI LO TARGETS VERDICT. PLACE is the local the
 * store goes into or through (* none, - no place), TARGETS the parameters it
 * reaches; the verdict is J's: ok, up (passed to the callers), refused, or -
 * (nothing judged, and no numbers) */
static void list_store(const struct store *t)
{
	static const char *const how[] = {
		[SH_ASSIGN] = "assign", [SH_MAPKEY] = "key", [SH_PUSH] = "push", [SH_EXTEND] = "extend",
		[SH_SLAB] = "slab", [SH_INTO] = "into", [SH_KEEP] = "keep", [SH_KEPT] = "kept",
		[SH_SORT] = "sort", [SH_TASK] = "task", [SH_LIT] = "lit", [SH_HOLD] = "hold",
	};
	const struct node *at = t->value ? t->value : t->at, *p = t->place;
	const struct sym *y;
	const char *sep = "";
	int i;

	if (!is_mainfile(at))
		return;
	if (p && p->kind == N_UNARY && p->unary.op == T_AMP)
		p = p->unary.operand;
	y = p ? place_var(p) : NULL;
	printf("%s:%d:%d %s %s ", store_list, at->line, at->col, how[t->how], y ? y->name : p ? "*" : "-");
	if (t->flags & SF_NOJUDGE) {
		puts("- - - -");
		return;
	}
	printf("%d %d ", t->vd, t->lo);
	for (i = 0; i < 64; i++)
		if (t->targets & pbit(i)) {
			printf("%s%d", sep, i);
			sep = ",";
		}
	printf("%s %s\n", *sep ? "" : "-", t->vd <= t->lo ? "ok" : t->lo < 0 && t->vd <= 0 ? "up" : "refused");
}

void do_store(struct esc *s, struct store *t)
{
	store_holds(s, t);
	/* (passed up: harmless here, but the caller may hand over memory that outlives its pools) */
	if (!(t->flags & SF_NOJUDGE) && !judge(s, t->vd, t->lo, t->targets, &t->v, t->site) &&
	    !(t->flags & SF_IGNORE) && s->report) {
		if (t->how == SH_KEEP && !t->msg.marked) /* (its signature says so, keep; nothing to show inside it) */
			store_note(t->callee, t->param, 0);
		store_refuse(s, t);
	}
	if (!(t->flags & SF_NOLOCAL))
		store_local(s, t);
	if (store_list && s->report)
		list_store(t);
}
