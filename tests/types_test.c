/* The checker's classifiers of what a value of a type holds (tclass.c:
 * region, refs, sptr, ref, owned, slab, list), over every type built from the
 * leaves and constructors below to depth 3: wrapping a value in a struct, an
 * enum, a ?T or a !T changes nothing about what it holds (a !T classed as
 * holding nothing was hole 7), containers hold what their elements do, and a
 * classifier that says yes implies the wider ones do. */
#include <stdio.h>
#include <string.h>
#include "escape.h"
#include "types.h"

int esc_refs(const struct type *t);

#define MAX 40000

static struct type pool[MAX];
static struct field fpool[MAX];
static const struct type *all[MAX];
static int npool, nfield, nall, bad, checks;

static struct type *mk(enum type_kind k, struct type *elem)
{
	struct type *t = &pool[npool++];

	t->kind = k;
	t->elem = elem;
	return t;
}

static struct type *agg(enum type_kind k, struct type *f)
{
	struct type *t = mk(k, NULL);

	t->fields = &fpool[nfield++];
	t->fields->name = "f";
	t->fields->type = f;
	return t;
}

enum { P_REGION, P_REFS, P_SPTR, P_REF, P_OWNED, P_SLAB, P_LIST, NP };

static const char *const pname[NP] = { "esc_region", "esc_refs", "has_sptr", "has_ref", "is_owned",
                                      "slab", "list" };

static int p(int i, const struct type *t)
{
	switch (i) {
	case P_REGION: return esc_region(t);
	case P_REFS: return esc_refs(t);
	case P_SPTR: return has_sptr(t);
	case P_REF: return has_ref(t);
	case P_OWNED: return is_owned(t);
	case P_SLAB: return tholds(t, TH_SLAB);
	default: return tholds(t, TH_LIST);
	}
}

static void show(const struct type *t)
{
	static const char *const k[] = { "void", "bool", "int", "float", "string", "&", "C", "struct", "[]", "map ",
	                                 "chan ", "dec", "enum", "fn", "!", "?", "T", "error", "none", "id", "iface" };

	for (; t; t = t->kind == TY_STRUCT || t->kind == TY_ENUM ? (t->fields ? t->fields->type : NULL) : t->elem)
		fprintf(stderr, "%s%s", k[t->kind], t->kind == TY_STRUCT || t->kind == TY_ENUM ? "{" : "");
}

static void expect(const char *law, int i, const struct type *t, int got, int want)
{
	checks++;
	if (got == want)
		return;
	if (bad++ < 20) {
		fprintf(stderr, "types_test: %s: %s is %d, not %d, of ", law, pname[i], got, want);
		show(t);
		fprintf(stderr, "\n");
	}
}

int main(void)
{
	/* the leaves, and what each holds: region, refs, sptr, ref, owned,
	 * slab, list */
	static const struct { enum type_kind k; int is[NP]; } leaf[] = {
		{ TY_BOOL, { 0, 0, 0, 0, 0, 0, 0 } },
		{ TY_INT, { 0, 0, 0, 0, 0, 0, 0 } },
		{ TY_FLOAT, { 0, 0, 0, 0, 0, 0, 0 } },
		{ TY_DEC, { 0, 0, 0, 0, 0, 0, 0 } },
		{ TY_ID, { 0, 0, 0, 0, 0, 0, 0 } },
		{ TY_CNAME, { 0, 0, 0, 0, 0, 0, 0 } },
		{ TY_STRING, { 1, 0, 0, 0, 1, 0, 0 } },
		{ TY_FN, { 1, 1, 1, 1, 0, 0, 0 } },
		{ TY_IFACE, { 1, 1, 1, 1, 0, 0, 0 } },
		{ TY_PTR, { 0, 1, 0, 1, 0, 0, 0 } }, /* &int: no arena memory, but a local's address (hole 9) */
	};
	int nleaf = (int)(sizeof leaf / sizeof *leaf), i, j, d, from, to;

	for (i = 0; i < nleaf; i++) {
		all[nall] = leaf[i].k == TY_STRING ? &ty_string :
		            mk(leaf[i].k, leaf[i].k == TY_PTR ? (struct type *)all[1] : NULL); /* all[1]: int */
		for (j = 0; j < NP; j++)
			expect("leaf", j, all[nall], p(j, all[nall]), leaf[i].is[j]);
		nall++;
	}
	for (d = 0, from = 0; d < 3; d++, from = to) {
		to = nall;
		for (i = from; i < to; i++) {
			struct type *t = (struct type *)all[i], *s = agg(TY_STRUCT, t), *w[3], *ref, *c, *l;
			int n = 0;

			w[n++] = s;
			w[n++] = agg(TY_ENUM, t);
			if (t->kind != TY_PTR && t->kind != TY_ID) /* a value option */
				w[n++] = mk(TY_OPTION, t);
			while (n--) {
				for (j = 0; j < NP; j++)
					expect("wrapped", j, w[n], p(j, w[n]), p(j, t));
				all[nall++] = w[n];
			}
			c = mk(TY_RESULT, t); /* a function's result only: nothing is built from it */
			for (j = 0; j < P_OWNED; j++)
				expect("!T", j, c, p(j, c), p(j, t));
			c = mk(TY_SLICE, t);
			expect("slice", P_REGION, c, p(P_REGION, c), 1);
			expect("slice", P_REFS, c, p(P_REFS, c), 1);
			expect("slice", P_SPTR, c, p(P_SPTR, c), p(P_SPTR, t));
			expect("slice", P_REF, c, p(P_REF, c), p(P_REF, t));
			expect("slice", P_OWNED, c, p(P_OWNED, c), 1);
			expect("slice", P_SLAB, c, p(P_SLAB, c), p(P_SLAB, t));
			expect("slice", P_LIST, c, p(P_LIST, c), p(P_LIST, t));
			all[nall++] = c;
			c = mk(TY_MAP, t);
			c->key = (struct type *)all[1];
			expect("map", P_REGION, c, p(P_REGION, c), 1);
			expect("map", P_REFS, c, p(P_REFS, c), 1);
			expect("map", P_SPTR, c, p(P_SPTR, c), p(P_SPTR, t));
			expect("map", P_REF, c, p(P_REF, c), 1);
			expect("map", P_OWNED, c, p(P_OWNED, c), 0);
			expect("map", P_SLAB, c, p(P_SLAB, c), p(P_SLAB, t));
			expect("map", P_LIST, c, p(P_LIST, c), p(P_LIST, t));
			c->slab = 1;
			expect("slab", P_SLAB, c, p(P_SLAB, c), 1);
			c->slab = 0;
			all[nall++] = c;
			c = mk(TY_CHAN, t);
			for (j = 0; j < NP; j++)
				expect("chan", j, c, p(j, c), j < P_OWNED);
			all[nall++] = c;
			/* &S of a struct holding t, and ?&S: the same */
			ref = mk(TY_PTR, s);
			for (j = 0; j < NP; j++)
				expect("&S", j, ref, p(j, ref), j < P_OWNED);
			c = mk(TY_OPTION, ref);
			for (j = 0; j < NP; j++)
				expect("?&S", j, c, p(j, c), p(j, ref));
			/* a pointer to a list: a list, and as arena memory as &S */
			l = mk(TY_PTR, mk(TY_SLICE, t));
			l->list = 1;
			for (j = 0; j < NP; j++)
				expect("list", j, l, p(j, l), j < P_OWNED || j == P_LIST);
			all[nall++] = ref;
			all[nall++] = c;
		}
	}
	/* a type that holds a container of itself: the question is asked again inside
	 * itself, and the second visit adds nothing (the loop was a stack overflow in
	 * gxc, crashfuzz 20800016164). Expected: region, refs, sptr, ref, owned, slab, list */
	{
		static const struct { const char *name; enum type_kind kind, outer; int slab, second, want[NP]; } cyc[] = {
			{ "S{[]S}", TY_SLICE, TY_STRUCT, 0, 0, { 1, 1, 0, 0, 1, 0, 0 } },
			{ "S{map[int]S}", TY_MAP, TY_STRUCT, 0, 0, { 1, 1, 0, 1, 0, 0, 0 } },
			{ "S{slab[S]}", TY_MAP, TY_STRUCT, 1, 0, { 1, 1, 0, 1, 0, 1, 0 } },
			{ "S{cell[S]}", TY_MAP, TY_STRUCT, 0, 0, { 1, 1, 0, 1, 0, 0, 0 } },
			{ "S{?slab[S]}", TY_OPTION, TY_STRUCT, 1, 0, { 1, 1, 0, 1, 0, 1, 0 } },
			{ "E{map[int]E}", TY_MAP, TY_ENUM, 0, 0, { 1, 1, 0, 1, 0, 0, 0 } },
			/* a field after the cut one is still looked at: a list[int] */
			{ "S{[]S, list[int]}", TY_SLICE, TY_STRUCT, 0, 1, { 1, 1, 1, 1, 1, 0, 1 } },
		};
		int ci;

		for (ci = 0; ci < (int)(sizeof cyc / sizeof *cyc); ci++) {
			struct type *s = mk(cyc[ci].outer, NULL), *c = mk(cyc[ci].kind == TY_OPTION ? TY_MAP : cyc[ci].kind, s);
			struct field *f1 = &fpool[nfield++], *f2 = &fpool[nfield++];

			c->key = (struct type *)all[1];
			c->slab = cyc[ci].slab;
			f1->name = "f";
			f1->type = cyc[ci].kind == TY_OPTION ? mk(TY_OPTION, c) : c;
			s->fields = f1;
			if (cyc[ci].second) {
				struct type *l = mk(TY_PTR, mk(TY_SLICE, (struct type *)all[1]));

				l->list = 1;
				f2->name = "g";
				f2->type = l;
				f1->next = f2;
			}
			for (j = 0; j < NP; j++)
				expect(cyc[ci].name, j, s, p(j, s), cyc[ci].want[j]);
		}
	}
	for (i = 0; i < nall; i++) {
		const struct type *t = all[i];

		if (p(P_SPTR, t) || p(P_OWNED, t))
			expect("implies", P_REGION, t, p(P_REGION, t), 1);
		if (p(P_REF, t) || p(P_SPTR, t))
			expect("implies", P_REFS, t, p(P_REFS, t), 1);
	}
	if (bad) {
		fprintf(stderr, "types_test: %d of %d checks failed\n", bad, checks);
		return 1;
	}
	printf("types: ok (%d types, %d checks)\n", nall, checks);
	return 0;
}
