/* What a value of a type holds: one table, for every question the checker
 * asks of a type. Each kind answers all of them in one row, so a type
 * constructor can't be looked through for one question and not for another
 * (holes 7 and 9 were kinds one classifier of several got wrong).
 * tests/types_test.c checks the answers over types to depth 3. The -P checks
 * the emitter writes (emit.c, has_ref_) classify types on their own, on
 * purpose: they are how a wrong row here gets caught. */
#include "check.h"
#include "escape.h"
#include "kinds.h"
#include "types.h"

/* a row's answer to one question */
enum answer {
	NO,
	YES,
	ELEM,      /* as the element type answers */
	KEYELEM,   /* the key or the element does */
	FIELDS,    /* some field does */
	SPTR,      /* if it points to a struct, an enum or a list (is_sptr) */
	LIST,      /* if it is a pointer to a list */
	SLABELEM,  /* a slab, or the element does */
	RES        /* a !T: as its T answers (res_value) */
};

/* every column, so that a new row, or a new question, can't leave one out */
#define ROW(region, refs, sptr, ref, owned, slab, list)                                                           \
	do {                                                                                                      \
		static const enum answer row[TH__COUNT] = { region, refs, sptr, ref, owned, slab, list };         \
		a = row[q];                                                                                       \
	} while (0)

/* the structs and enums being asked about, innermost first: a type that holds
 * a container of itself (struct Node { next slab[Node] }) is asked again
 * inside its own question, and every answer is "some path reaches a yes", so
 * the second visit adds nothing and says no */
struct path {
	const struct type *t;
	const struct path *up;
};

static int holds(const struct type *t, enum tfact q, const struct path *up)
{
	const struct field *f;
	struct path here;
	enum answer a = NO;

	switch (t->kind) {
	/*                         region  refs    sptr     ref     owned   slab      list */
	case TY_STRING:       ROW(YES,    NO,     NO,      NO,     YES,    NO,       NO);     break;
	case TY_PTR:          ROW(SPTR,   YES,    SPTR,    YES,    NO,     NO,       LIST);   break;
	case TY_SLICE:        ROW(YES,    YES,    ELEM,    ELEM,   YES,    ELEM,     ELEM);   break;
	/* a map copies what it owns when stored into one, not when it is the value stored */
	case TY_MAP:          ROW(YES,    YES,    KEYELEM, YES,    NO,     SLABELEM, ELEM);   break;
	case TY_CHAN: /* sptr: lift can't copy a channel */
	case TY_FN:   /* a function value: as a struct holding its context, which a call may write through */
	case TY_IFACE: /* an interface value: the pointer it holds */
	                      ROW(YES,    YES,    YES,     YES,    NO,     NO,       NO);     break;
	case TY_OPTION: /* ?&T answers as &T: no for every question its element says no to */
	                      ROW(ELEM,   ELEM,   ELEM,    ELEM,   ELEM,   ELEM,     ELEM);   break;
	case TY_STRUCT: case TY_ENUM:
	                      ROW(FIELDS, FIELDS, FIELDS,  FIELDS, FIELDS, FIELDS,   FIELDS); break;
	/* a result is only ever a function's: no field, element, key or parameter has
	 * one, so owned, slab and list never meet it */
	case TY_RESULT:       ROW(RES,    RES,    RES,     RES,    NO,     NO,       NO);     break;
	case TY_CNAME: case TK_PLAIN: case TK_ABSTRACT:
		break;
	}
	if (t->kind == TY_STRUCT || t->kind == TY_ENUM) {
		for (here.up = up; here.up; here.up = here.up->up)
			if (here.up->t == t)
				return 0;
	}
	here.t = t;
	here.up = up;
	switch (a) {
	case NO:
		return 0;
	case YES:
		return 1;
	case ELEM:
		return holds(t->elem, q, &here);
	case KEYELEM:
		return holds(t->key, q, &here) || holds(t->elem, q, &here);
	case FIELDS:
		for (f = t->fields; f; f = f->next)
			if (holds(f->type, q, &here))
				return 1;
		return 0;
	case SPTR:
		return is_sptr(t);
	case LIST:
		return t->list;
	case SLABELEM:
		return t->slab || holds(t->elem, q, &here);
	case RES:
		return res_value(t) != t && holds(res_value(t), q, &here);
	}
	return 0;
}

int tholds(const struct type *t, enum tfact q)
{
	return holds(t, q, NULL);
}

/* t's values may point into an arena */
int esc_region(const struct type *t)
{
	return tholds(t, TH_REGION);
}

/* could a callee store something through a value of t? */
int esc_refs(const struct type *t)
{
	return tholds(t, TH_REFS);
}

/* does a value of t hold an &S (or a function, interface or channel)? */
int has_sptr(const struct type *t)
{
	return tholds(t, TH_SPTR);
}

/* does t hold references a map stores as they are? Every pointer is one: a
 * &int or &[]T never points into an arena (esc_region says no) but may hold a
 * local's address. Counting only pointers to structs was hole 9. */
int has_ref(const struct type *t)
{
	return tholds(t, TH_REF);
}

/* Maps own their entries (milestone 18): storing copies the bytes of strings
 * and slices (recursively through structs, enums and options) into the map;
 * pointers and maps inside are references, stored as they are. */
int is_owned(const struct type *t)
{
	return tholds(t, TH_OWNED);
}
