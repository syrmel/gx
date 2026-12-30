/* Pass 3, calls: what a call does to its arguments (the call rules of
 * INVARIANTS section 6): data a callee stores through an argument, keeps
 * or makes, judged by J against the summaries of esc_sum.c. Split from
 * escape.c; what it shares is declared in esc_int.h. */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "esc_int.h"

void mark_bits(struct esc *s, uint64_t *set, uint64_t bits)
{
	if ((*set | bits) != *set) {
		*set |= bits;
		s->changed = 1;
	}
}

static const char *param_name(const struct sym *y, int i);

/* How deep the data a callee can reach through argument a may live: what a
 * pointer points to as well as the value. */
static int arg_depth(const struct esc *s, const struct node *a)
{
	const struct node *x;
	int d, r = own_depth(s, a);

	if (a->kind == N_UNARY && a->unary.op == T_AMP && !is_alloc(a->unary.operand)) {
		for (x = a->unary.operand; x->kind == N_FIELD && x->field.base->ty &&
		     x->field.base->ty->kind != TY_PTR; x = x->field.base) {
		}
		if (x->kind == N_IDENT && x->sym && x->sym->kind == SYM_VAR)
			d = x->sym->pool;
		else if (x->kind == N_FIELD && x->field.base->ty)
			d = vdepth(s, x->field.base);
		else if (x->kind == N_INDEX && x->index.base->ty->kind != TY_MAP)
			d = vdepth(s, x->index.base);
		else if (x->kind == N_UNARY && x->unary.op == T_STAR)
			d = vdepth(s, x->unary.operand);
		else
			d = s->depth;
	} else {
		d = vdepth(s, a);
	}
	return d > r ? d : r;
}

/* parameter i's name, or for a function value its number (0: its context) */
static void arg_name(const struct sym *y, int i, char *buf, size_t n)
{
	if (y && y->kind == SYM_FN)
		snprintf(buf, n, "%s", param_name(y, i));
	else if (i == 0)
		snprintf(buf, n, "the memory it is bound to");
	else
		snprintf(buf, n, "argument %d", i);
}

/* Notes for the next error: where y stores through parameter i (data it
 * makes itself, with fresh), following the calls it does that through down
 * to the store itself. */
void store_note(const struct sym *y, int i, int fresh)
{
	const struct node **sites, *at, *callee, *x;
	const struct sym *z;
	int hop, k;

	for (hop = 0; hop < 4; hop++) {
		if (!y || y->kind != SYM_FN || !(sites = fresh ? y->sfat : y->sat) || !(at = sites[i < 63 ? i : 63]))
			return;
		callee = at->kind == N_CALL ? at->call.callee : NULL;
		z = callee && callee->sym && callee->sym->kind == SYM_FN ? callee->sym : NULL;
		if (!z) {
			const char *via = callee && callee->kind == N_FIELD && strcmp(callee->field.name, "push") &&
			                  strcmp(callee->field.name, "extend") ? callee->field.name : NULL;

			cnote(at, "%s stores %sinto %s here%s%s%s", y->name, fresh ? "data it makes itself " : "",
			      param_name(y, i), via ? " (" : "", via ? via : "", via ? ")" : "");
			return;
		}
		cnote(at, "%s stores %sinto %s through %s()", y->name, fresh ? "data it makes itself " : "",
		      param_name(y, i), z->name);
		for (k = 0; (x = call_arg(at, k)); k++) /* which of z's parameters b went to */
			if ((pmask(x) & pbit(i)) && (z->stores & pbit(k)))
				break;
		if (!x)
			return;
		if (fresh && !(z->sfresh & pbit(k)))
			fresh = 0; /* y's own data, stored by z as a parameter's */
		y = z;
		i = k;
	}
}

/* May a callee leave a reference in what an argument of type t gives it?
 * Not through a reference to memory that can't hold one (a list of strings);
 * through anything else that has one (a struct passed by value, holding a
 * pointer; a function value or interface, bound to anything) it may. */
static int takes_refs(const struct type *t)
{
	const struct type *u = is_ptropt(t) ? t->elem : t;

	if (u->kind == TY_PTR || u->kind == TY_SLICE || u->kind == TY_MAP || u->kind == TY_CHAN)
		return holds_refs(u);
	return esc_refs(t);
}

/* Argument a of a call to fs->name (parameter i of y), which may store through it:
 * what it stores there must outlive a's memory. */
/* ... made_depth: the home of what the callee makes: this pool's, or for a task the pool placed at its
 * taskgroup (gd + 1: it dies when the task ends) */
void esc_arg(struct esc *s, const struct node *call, const struct fsum *fs, const struct sym *y,
                    int i, const struct node *a, int made_depth)
{
	uint64_t from = fs->src[i < 63 ? i : 63];
	const struct node *x;
	char name[120], own[120], pi[32], pj[32];
	int j, vd, may;
	struct store_site t = {0};

	if (!esc_refs(a->ty))
		return;
	for (j = 0; (x = call_arg(call, j)); j++) /* what the callee stores through a: a holds those now */
		if (from & pbit(j)) {
			struct store h = {.how = SH_HOLD, .flags = SF_NOJUDGE | SF_NOLOCAL | SF_GIVEN,
			                  .place = a, .value = x};

			if (a->kind == N_UNARY && a->unary.op == T_AMP ? esc_refs(a->unary.operand->ty) : takes_refs(a->ty))
				h.flags |= SF_THROUGH;
			vsrc_of(s, x, &h.v);
			do_store(s, &h);
		}
	arg_name(y, i, pi, sizeof pi);
	may = held_name(a->kind == N_UNARY && a->unary.op == T_AMP ? a->unary.operand : a, s->depth, name, sizeof name);
	if (name[0] == '\'' || may)
		;
	else if (!strncmp(pi, "the ", 4)) /* a function value's context */
		snprintf(name, sizeof name, "that memory");
	else
		snprintf(name, sizeof name, "the %s given", pi);
	place_name(a->kind == N_UNARY && a->unary.op == T_AMP ? a->unary.operand : a, own, sizeof own);
	if (own[0] != '\'')
		snprintf(own, sizeof own, "%s", name);
	t.lo = own_depth(s, a); /* a's own memory: what the callee stores through; what it holds may be older */
	t.name = name;
	t.callee = fs->name;
	t.pi = pi;
	t.pj = pj;
	t.own = own;
	t.may = may;
	if (fs->fresh & pbit(i)) {
		struct store st = {.how = SH_INTO, .flags = SF_NOLOCAL, .at = a, .site = call, .place = a,
		                   .vd = made_depth, .lo = ref_depth(s, a), .targets = pmask(a), .v = v_made};

		st.msg = t;
		st.msg.how = ST_INTO; /* (its signature says so: nothing inside) */
		st.msg.vd = made_depth;
		do_store(s, &st);
	}
	for (j = 0; (x = call_arg(call, j)); j++) {
		if (!(from & pbit(j)))
			continue;
		struct store st = {.how = SH_KEEP, .flags = SF_NOLOCAL, .at = x, .site = call, .place = a,
		                   .value = x, .callee = y, .param = i};

		vd = arg_depth(s, x);
		vsrc_of(s, x, &st.v);
		st.vd = vd;
		st.lo = ref_depth(s, a);
		st.targets = pmask(a);
		arg_name(y, j, pj, sizeof pj);
		st.msg = t;
		st.msg.how = ST_KEEP;
		st.msg.vd = vd;
		st.msg.marked = y && y->kind == SYM_FN && y->decl && y->decl->fn.marks; /* (not a C function's) */
		st.msg.ptr = has_sptr(x->ty);
		do_store(s, &st);
	}
}

/* parameter i of the function y calls (the receiver first), for messages */
static const char *param_name(const struct sym *y, int i)
{
	const struct node *p;

	if (!y || y->kind != SYM_FN)
		return "its arguments";
	if (y->decl->fn.recv && i-- == 0)
		return y->decl->fn.recv->param.name;
	for (p = y->decl->fn.params; p && i > 0; p = p->next)
		i--;
	return p ? p->param.name : "its arguments";
}

/* a builtin method that may store its arguments in its receiver: of a
 * slice, list, map or channel (a G or function value call says what it
 * stores in its summary: esc_arg) */
static int holds_args(const struct node *callee)
{
	const struct type *t;

	if (callee->sym || callee->kind != N_FIELD || !(t = callee->field.base->ty))
		return 0;
	return t->kind == TY_SLICE || t->kind == TY_MAP || t->kind == TY_CHAN || (t->kind == TY_PTR && t->list);
}

/* sort's less stores v's data (as deep as vd) into what it is bound to */
static void sort_store(struct esc *s, const struct node *n, int vd, const struct vsrc *v)
{
	const struct node *a = n->call.args;
	struct store t = {.how = SH_SORT, .flags = SF_IGNORE | SF_NOLOCAL, .at = n, .site = n, .place = a,
	                  .vd = vd, .lo = ref_depth(s, a), .targets = pmask(a), .v = *v};

	do_store(s, &t);
}

void esc_call(struct esc *s, struct node *n)
{
	call_waits(s, n);
	call_effects(s, n);
	struct node *callee = n->call.callee, *a;
	const struct sym *y = callee->sym;
	struct fsum fs;

	excl_call(s, n);
	if (!y || y->kind != SYM_FN) { /* a builtin, a C function or a function value: any argument may be stored into any
	                                * other (the finer rule 23: what the first holds may now be older) */
		const struct node *all[66];
		int i, j, k = 0;

		if (callee->kind == N_FIELD && callee->field.base->ty) /* s.push(v): the receiver too */
			all[k++] = callee->field.base;
		for (i = 0; k < 64 && (all[k] = call_arg(n, i)); i++)
			k++;
		for (i = 0; i < k; i++)
			for (j = 0; j < k; j++)
				if (i != j) {
					struct store h = {.how = SH_HOLD, .flags = SF_NOJUDGE | SF_NOLOCAL,
					                  .place = all[i], .value = all[j]};

					if (i == 0 && holds_args(callee) && takes_refs(all[0]->ty)) /* s.push(v), ch.send(v) */
						h.flags |= SF_THROUGH;
					do_store(s, &h);
				}
	}
	if (s->niters) { /* stage E: what may change a collection a loop around reads in place */
		const struct node *x;
		uint64_t mut = call_muts(n, NULL);
		int i;

		if (!y && callee->kind == N_FIELD && callee->field.base->ty) {
			const struct type *bt = callee->field.base->ty;
			const char *m = callee->field.name;

			if ((bt->kind == TY_SLICE && (!strcmp(m, "push") || !strcmp(m, "extend") || !strcmp(m, "sort") ||
			                              list_m(m))) ||
			    (bt->kind == TY_MAP && (!strcmp(m, "add") || !strcmp(m, "remove"))))
				excl_change_expr(s, n, callee->field.base);
		}
		for (i = 0; i < 64 && (x = call_arg(n, i)); i++)
			if ((mut >> i & 1) && x->ty && esc_refs(x->ty))
				excl_change_expr(s, x, x);
	}
	if (!y && callee->kind == N_FIELD && callee->field.base->ty) { /* methods of slices, maps, channels */
		const struct type *bt = callee->field.base->ty;
		const char *m = callee->field.name;

		if ((bt->kind == TY_SLICE && (strcmp(m, "sort") == 0 || strcmp(m, "push") == 0 || strcmp(m, "extend") == 0 ||
		                              strcmp(m, "cptr") == 0 || list_m(m))) || /* cptr(): for C to fill */
		    (bt->kind == TY_MAP && (strcmp(m, "add") == 0 || strcmp(m, "remove") == 0)) ||
		    bt->kind == TY_CHAN)
			mark_writes(s, pmask_w(callee->field.base));
		if (bt->kind == TY_MAP && bt->slab && strcmp(m, "add") == 0) {
			/* s.add(v): stored as m[k] = v is, the slab copying what it owns, the
			 * pointers in v kept as they are */
			struct node ix;
			const struct node *a = n->call.args;

			memset(&ix, 0, sizeof ix);
			ix.kind = N_INDEX;
			ix.line = n->line;
			ix.col = n->col;
			ix.ty = bt->elem;
			ix.index.base = callee->field.base;
			ix.index.index = (struct node *)a;
			struct store st = {.how = SH_SLAB, .at = n, .site = n, .place = &ix, .value = a};

			if (esc_region(bt->elem) && has_ref(bt->elem)) {
				vsrc_of(s, a, &st.v);
				st.vd = vdepth(s, a);
				st.lo = storage_depth(s, &ix);
				st.targets = pmask(&ix);
			} else {
				st.flags = SF_NOJUDGE;
			}
			do_store(s, &st);
		}
	}
	if (y && y->kind == SYM_BUILTIN && strcmp(y->name, "parallel") == 0 && s->report) {
		const struct node *work = n->call.args->next;
		const char *name = "this function value";
		uint64_t w = 0;

		if (work->kind == N_CALL && is_builtin_call(work, "bind")) { /* bind(f, x): f(x, i, n) */
			w = work->call.args->sym->writes & pbit(0);
			name = work->call.args->sym->name;
		} else if (!(work->kind == N_IDENT && work->sym && work->sym->kind == SYM_FN)) {
			fsum_type(work->ty, &fs); /* the value (what it is bound to) first, then i, n */
			w = fs.writes & pbit(0);
		}
		if (w)
			ecerr(10, s->c, work, E2018, "%s may write through what it is bound to, which every worker shares: workers "
			     "may only read it (give each its part through i, or return results)", name);
	}
	if (!y && callee->kind == N_FIELD && callee->field.base->ty && callee->field.base->ty->kind == TY_SLICE &&
	    strcmp(callee->field.name, "sort") == 0 && n->call.args) { /* xs.sort(less): less gets elements */
		fsum_type(n->call.args->ty, &fs);
		type_mask(n->call.args->ty, &fs); /* (rule 11 from less's type, keep) */
		if (fs.stores && s->depth == 0) {
			struct vsrc v;

			mark_stores(s, pmask(callee->field.base), &v_made, n);
			/* sort calls less(xs[i], xs[j]): what less stores into what it is
			 * bound to (parameter 0) is the elements' data, or its own; at
			 * depth 0 the judgment records it in this function's summary */
			if ((fs.stores & pbit(0)) && (fs.src[0] & (pbit(1) | pbit(2)))) {
				vsrc_of(s, callee->field.base, &v);
				sort_store(s, n, vdepth(s, callee->field.base), &v);
			}
			if ((fs.stores & pbit(0)) && (fs.fresh & pbit(0)))
				sort_store(s, n, s->depth, &v_made);
		} else if (fs.stores && s->report) {
			char nm[200];

			place_name(callee->field.base, nm, sizeof nm);
			ecerr(11, s->c, n->call.args, E2019, "the less function given to the sort of %s may store pool data "
			     "through its arguments; sort outside the pool", nm);
		}
		return;
	}
	if (!y && callee->kind == N_FIELD && callee->field.base->ty &&
	    callee->field.base->ty->kind == TY_SLICE &&
	    (strcmp(callee->field.name, "push") == 0 || strcmp(callee->field.name, "extend") == 0 ||
	     strcmp(callee->field.name, "insert") == 0)) {
		/* s.push(v), s.extend(vs), l.insert(i, v): v / the elements of vs are stored in s */
		struct node *base = callee->field.base;
		const struct node *a = callee->field.name[0] == 'i' ? n->call.args->next : n->call.args;
		int sd = storage_depth(s, base);
		struct store st = {.how = callee->field.name[0] == 'e' ? SH_EXTEND : SH_PUSH, .at = n, .site = n,
		                   .place = base, .value = a, .lo = sd, .what = "cannot push"};

		if (st.how == SH_PUSH) {
			vsrc_of(s, a, &st.v);
			st.vd = vdepth(s, a);
		} else if (esc_region(base->ty->elem)) { /* extend copies the elements, not the slice */
			elem_src(s, n->call.args, &st.v);
			st.vd = elem_depth(s, n->call.args);
		} else {
			st.flags = SF_NOJUDGE;
		}
		if (!(st.flags & SF_NOJUDGE))
			st.targets = pmask(base);
		do_store(s, &st);
		n->aux = sd < 0 ? -1 : sd == s->depth ? 0 : 1 + sd; /* grow it in its own arena */
		return;
	}
	if (!call_sum(n, &fs))
		return;
	if ((fs.keeps | fs.rets) && s->report) { /* &a[i] lives only for the call */
		const struct node *x;
		int i;

		for (i = 0; (x = call_arg(n, i)); i++)
			if (x->kind == N_UNARY && x->unary.elem && ((fs.keeps | fs.rets) & pbit(i)))
				ecerr(12, s->c, x, E2020, "%s %s %s, so a slice element's address can't be passed for it (it could "
				     "outlive the call)", fs.name, fs.keeps & pbit(i) ? "keeps" : "may return",
				     param_name(y, i));
	}
	if (fs.keeps) {
		const struct node *x;
		int i;

		for (i = 0; (x = call_arg(n, i)); i++)
			if (fs.keeps & pbit(i)) {
				char what[128];

				snprintf(what, sizeof what, "%s keeps this argument, so it can't be", fs.name);
				struct store t = {.how = SH_KEPT, .flags = SF_NOJUDGE, .value = x, .what = what};

				do_store(s, &t);
			}
	}
	if (fs.writes) {
		const struct node *x;
		int i;

		for (i = 0; (x = call_arg(n, i)); i++)
			if (fs.writes & pbit(i))
				mark_writes(s, pmask_w(x));
	}
	if (!fs.stores)
		return;
	{
		const struct node *x;
		int i;

		for (i = 0; (x = call_arg(n, i)); i++) /* the receiver first, then the arguments */
			if (fs.stores & pbit(i))
				esc_arg(s, n, &fs, y, i, x, s->depth);
	}
	(void)a;
}
