#include <stdio.h>
#include <string.h>
#include "types.h"

struct type ty_void   = { .kind = TY_VOID, .name = "void", .cname = "void" };
struct type ty_bool   = { .kind = TY_BOOL, .name = "bool", .cname = "bool" };
struct type ty_i8     = { .kind = TY_INT, .bits = 8,  .is_signed = 1, .name = "i8",  .cname = "int8_t" };
struct type ty_i16    = { .kind = TY_INT, .bits = 16, .is_signed = 1, .name = "i16", .cname = "int16_t" };
struct type ty_i32    = { .kind = TY_INT, .bits = 32, .is_signed = 1, .name = "i32", .cname = "int32_t" };
struct type ty_i64    = { .kind = TY_INT, .bits = 64, .is_signed = 1, .name = "int", .cname = "int64_t" };
struct type ty_u8     = { .kind = TY_INT, .bits = 8,  .name = "u8",  .cname = "uint8_t" };
struct type ty_u16    = { .kind = TY_INT, .bits = 16, .name = "u16", .cname = "uint16_t" };
struct type ty_u32    = { .kind = TY_INT, .bits = 32, .name = "u32", .cname = "uint32_t" };
struct type ty_u64    = { .kind = TY_INT, .bits = 64, .name = "u64", .cname = "uint64_t" };
struct type ty_usize  = { .kind = TY_INT, .bits = 64, .name = "usize", .cname = "size_t" };
struct type ty_f32    = { .kind = TY_FLOAT, .bits = 32, .name = "f32", .cname = "float" };
struct type ty_f64    = { .kind = TY_FLOAT, .bits = 64, .name = "f64", .cname = "double" };
struct type ty_decimal = { .kind = TY_DEC, .name = "decimal", .cname = "gxr_dec" };
struct type ty_string = { .kind = TY_STRING, .name = "string", .cname = "gxr_str" };
struct type ty_error  = { .kind = TY_ERROR, .name = "error", .cname = "gxr_str" };
struct type ty_none   = { .kind = TY_NONE, .name = "none", .cname = "void" };

const struct builtin builtins[] = {
	{ "void", &ty_void }, { "bool", &ty_bool },
	{ "int", &ty_int }, { "i8", &ty_i8 }, { "i16", &ty_i16 }, { "i32", &ty_i32 }, { "i64", &ty_i64 },
	{ "u8", &ty_u8 }, { "u16", &ty_u16 }, { "u32", &ty_u32 }, { "u64", &ty_u64 },
	{ "usize", &ty_usize }, { "f32", &ty_f32 }, { "f64", &ty_f64 }, { "decimal", &ty_decimal },
	{ "string", &ty_string },
};
const size_t n_builtins = sizeof builtins / sizeof builtins[0];

static struct type *cnames;
static struct type *wrapped_head, **wrapped_tail = &wrapped_head;
static struct type *slice_head, **slice_tail = &slice_head;
static struct type *struct_head, **struct_tail = &struct_head;
static struct type *map_head, **map_tail = &map_head;
static struct type *fn_head, **fn_tail = &fn_head;
static struct type *pmap_head, *pfn_head; /* maps and fn types over type parameters: interned, never emitted */
static int fn_count;

static char *concat(struct arena *a, const char *x, const char *y)
{
	size_t nx = strlen(x), ny = strlen(y);
	char *s = arena_alloc(a, nx + ny + 1);

	memcpy(s, x, nx);
	memcpy(s + nx, y, ny + 1);
	return s;
}

/* A C-identifier-safe spelling of t, used in generated type names. */
const char *type_mangle(struct arena *a, const struct type *t)
{
	switch (t->kind) {
	case TY_VOID:   return "void";
	case TY_BOOL:   return "bool";
	case TY_INT:    return t == &ty_int ? "i64" : t->name;
	case TY_FLOAT:  return t->name;
	case TY_DEC:    return "dec";
	case TY_STRING: return "str";
	case TY_PTR:    return concat(a, t->list ? (t->ro ? "q" : "l") : t->ro ? "k" : "p",
	                              type_mangle(a, t->list ? t->elem->elem : t->elem));
	case TY_CNAME:  return concat(a, "C", t->name + 2); /* cname may be "struct x" */
	case TY_STRUCT:
	case TY_ENUM:   return concat(a, "s", t->cname + 4); /* after "gxs_" */
	case TY_SLICE:  return concat(a, t->ro ? "r" : "a", type_mangle(a, t->elem));
	case TY_OPTION: return concat(a, "o", type_mangle(a, t->elem));
	case TY_MAP:    return concat(a, "m", t->cname + strlen(MAP_PREFIX)); /* keys mangle without '_' */
	case TY_FN:     return concat(a, "f", t->cname + strlen("gxr_fn_"));
	case TY_CHAN:   return concat(a, "c", type_mangle(a, t->elem));
	case TY_ID:     return concat(a, "h", type_mangle(a, t->elem));
	case TY_IFACE:  return concat(a, "i", t->cname + 4); /* after "gxs_" */
	default:        return "x";
	}
}

struct type *type_ptr(struct arena *a, struct type *elem)
{
	if (!elem->ptr) {
		struct type *t = ARENA_NEW(a, struct type);

		t->kind = TY_PTR;
		t->elem = elem;
		t->param = elem->param;
		t->name = concat(a, "&", elem->name);
		elem->ptr = t;
	}
	return elem->ptr;
}

/* const &T: nothing is written through it; the C type of &T, so &T
 * converts to it for free */
struct type *type_cptr(struct arena *a, struct type *elem)
{
	if (!elem->cptr) {
		struct type *t = ARENA_NEW(a, struct type);

		t->kind = TY_PTR;
		t->ro = 1;
		t->elem = elem;
		t->param = elem->param;
		t->name = elem->kind == TY_MAP || elem->kind == TY_CHAN ? concat(a, "read-only ", elem->name) /* a map's, ... */
		                                                        : concat(a, "read-only &", elem->name);
		elem->cptr = t;
	}
	return elem->cptr;
}

/* list[T], const list[T]: elem is []T (writable; const list[T] reads it as const []T) */
static struct type *mk_list(struct arena *a, struct type *elem, int ro)
{
	struct type *s = type_slice(a, elem), *t = ARENA_NEW(a, struct type);

	t->kind = TY_PTR;
	t->list = 1;
	t->ro = ro;
	t->elem = s;
	t->param = elem->param;
	t->name = concat(a, ro ? "read-only list[" : "list[", concat(a, elem->name, "]"));
	return t;
}

struct type *type_list(struct arena *a, struct type *elem)
{
	struct type *s = type_slice(a, elem);

	if (!s->lst)
		s->lst = mk_list(a, elem, 0);
	return s->lst;
}

struct type *type_clist(struct arena *a, struct type *elem)
{
	struct type *s = type_slice(a, elem);

	if (!s->clst)
		s->clst = mk_list(a, elem, 1);
	return s->clst;
}

struct type *type_ptr_as(struct arena *a, const struct type *t, struct type *e, int ro)
{
	if (t->kind == TY_PTR && t->list)
		return ro ? type_clist(a, e->elem) : type_list(a, e->elem);
	return ro ? type_cptr(a, e) : type_ptr(a, e);
}

static struct type *twin_head, **twin_tail = &twin_head;

struct type *type_twin_first(void) { return twin_head; }

/* The writable type with t's C type: const []U is []U's, const &T is &T's,
 * so a slice or pointer of them is that of the writable one (t if t is
 * writable all the way down) */
static struct type *writable(struct arena *a, struct type *t)
{
	struct type *e;

	switch (t->kind) {
	case TY_SLICE:
		e = writable(a, t->elem);
		return t->ro || e != t->elem ? type_slice(a, e) : t;
	case TY_PTR:
		e = writable(a, t->elem);
		return t->ro || e != t->elem ? type_ptr_as(a, t, e, 0) : t;
	case TY_FN: case TY_MAP: case TY_CHAN: case TY_OPTION: case TY_RESULT:
		return t->fbase ? t->fbase : t; /* a marked fn type, or one of such types: the emitted one */
	default:
		return t;
	}
}

/* a twin of w (of w's C type, not emitted) that is a G type of its own: t */
static struct type *twin_of(struct type *t, struct type *w)
{
	t->fbase = w;
	t->cname = w->cname;
	t->vnext = w->vnext;
	w->vnext = t;
	return t;
}

/* []T. One whose elements are const (const []U, const &T, a slice of them)
 * shares the C type of the writable twin ([]const []U is [][]U's), so a
 * [][]U converts to a const [][]U for free (no copy: the rows' headers
 * are the same bytes); it is a G type of its own, off the slice list. */
struct type *type_slice(struct arena *a, struct type *elem)
{
	if (!elem->slc) {
		struct type *t = ARENA_NEW(a, struct type), *w = writable(a, elem);

		t->kind = TY_SLICE;
		t->elem = elem;
		t->name = concat(a, "[]", elem->name);
		t->param = elem->param;
		if (w != elem) {
			t->twin = type_slice(a, w);
			t->cname = t->twin->cname;
			elem->slc = t;
			if (!t->param) {
				*twin_tail = t;
				twin_tail = &t->tnext;
			}
			return t;
		}
		t->cname = concat(a, SLICE_PREFIX, type_mangle(a, elem));
		elem->slc = t;
		if (!t->param) { /* types of generic bodies are never emitted */
			*slice_tail = t;
			slice_tail = &t->lnext;
		}
	}
	return elem->slc;
}

struct type *type_cname(struct arena *a, const char *name)
{
	struct type *t;

	for (t = cnames; t; t = t->next)
		if (strcmp(t->name + 2, name) == 0) /* by G name: struct C.x changes cname */
			return t;
	t = ARENA_NEW(a, struct type);
	t->kind = TY_CNAME;
	t->name = concat(a, "C.", name);
	t->cname = name;
	t->next = cnames;
	cnames = t;
	return t;
}

static struct type *wrap(struct arena *a, struct type *elem, enum type_kind k)
{
	struct type **cache = k == TY_RESULT ? &elem->res : &elem->opt;
	struct type *t, *w;

	if (*cache)
		return *cache;
	if (!elem->param && (w = writable(a, elem)) != elem) {
		/* ?const []T, ?fn(&T) under the C type of ?[]T, of ?fn(&T) unmarked, which is emitted */
		struct type *wt = wrap(a, w, k);

		t = ARENA_NEW(a, struct type);
		*t = *wt;
		t->elem = elem;
		t->name = concat(a, k == TY_RESULT ? "!" : "?", elem->name);
		t->opt = t->res = t->ptr = t->slc = NULL;
		t->wnext = NULL;
		*cache = twin_of(t, wt);
		return t;
	}
	t = ARENA_NEW(a, struct type);
	t->kind = k;
	t->elem = elem;
	t->name = concat(a, k == TY_RESULT ? "!" : "?", elem->name);
	t->cname = concat(a, k == TY_RESULT ? "gxr_res_" : "gxr_opt_", type_mangle(a, elem));
	t->param = elem->param;
	*cache = t;
	if (!t->param) {
		*wrapped_tail = t;
		wrapped_tail = &t->wnext;
	}
	return t;
}

struct type *type_result(struct arena *a, struct type *elem) { return wrap(a, elem, TY_RESULT); }
struct type *type_option(struct arena *a, struct type *elem) { return wrap(a, elem, TY_OPTION); }
struct type *type_wrapped_first(void) { return wrapped_head; }
struct type *type_slice_first(void) { return slice_head; }

/* Struct names are unique (the checker's scopes enforce it), so no lookup. */
struct type *type_struct(struct arena *a, const char *name)
{
	struct type *t = ARENA_NEW(a, struct type);

	t->kind = TY_STRUCT;
	t->name = name;
	t->cname = concat(a, "gxs_", name);
	return t;
}

/* The built-in error types: enum ErrorKind and struct Error { kind, code,
 * msg }, made once (by the checker; later callers may pass a NULL arena). */
static struct type *err_kind, *err_value;

const char *const error_kinds[] = {
	"Other", "Custom", "System", "NotFound", "Exists", "Denied", "NotDir", "IsDir", "NotEmpty",
	"Invalid", "Interrupted", "WouldBlock", "Broken", "TooLarge", "Cancelled", "TimedOut", NULL,
};

static struct field *new_field(struct arena *a, const char *name, struct type *t)
{
	struct field *f = ARENA_NEW(a, struct field);

	f->name = name;
	f->type = t;
	return f;
}

struct type *type_error_kind(struct arena *a)
{
	struct field **tail;
	int i;

	if (err_kind)
		return err_kind;
	err_kind = type_struct(a, "ErrorKind");
	err_kind->kind = TY_ENUM;
	tail = &err_kind->fields;
	for (i = 0; error_kinds[i]; i++) {
		*tail = new_field(a, error_kinds[i], &ty_void);
		tail = &(*tail)->next;
	}
	type_struct_order(err_kind);
	return err_kind;
}

struct type *type_error_value(struct arena *a)
{
	if (err_value)
		return err_value;
	err_value = type_struct(a, "Error");
	err_value->fields = new_field(a, "kind", type_error_kind(a));
	err_value->fields->next = new_field(a, "code", &ty_i64);
	err_value->fields->next->next = new_field(a, "msg", &ty_string);
	type_struct_order(err_value);
	return err_value;
}

struct type *type_param(struct arena *a, const char *name, int constraint)
{
	struct type *t = ARENA_NEW(a, struct type);

	t->kind = TY_PARAM;
	t->name = name;
	t->cname = "void"; /* never emitted */
	t->param = 1;
	t->constraint = constraint;
	return t;
}

void type_struct_order(struct type *t)
{
	*struct_tail = t;
	struct_tail = &t->snext;
}

struct type *type_struct_first(void) { return struct_head; }

struct type *type_map(struct arena *a, struct type *key, struct type *val)
{
	struct type *t;

	struct type *wk = writable(a, key), *wv = writable(a, val), *v;

	for (t = key->param || val->param ? pmap_head : map_head; t; t = t->mnext) {
		if (!t->cell && !t->slab && t->key == key && t->elem == val)
			return t;
		for (v = t->vnext; v; v = v->vnext)
			if (v->key == key && v->elem == val)
				return v;
	}
	if (!key->param && !val->param && (wk != key || wv != val)) { /* of a marked fn type: a twin */
		struct type *w = type_map(a, wk, wv);

		t = ARENA_NEW(a, struct type);
		*t = *w;
		t->key = key;
		t->elem = val;
		t->name = concat(a, concat(a, concat(a, "map[", key->name), "]"), val->name);
		t->mnext = NULL;
		t->ptr = t->slc = t->opt = t->res = NULL;
		return twin_of(t, w);
	}
	t = ARENA_NEW(a, struct type);
	t->kind = TY_MAP;
	t->key = key;
	t->elem = val;
	t->name = concat(a, concat(a, concat(a, "map[", key->name), "]"), val->name);
	t->cname = concat(a, concat(a, concat(a, MAP_PREFIX, type_mangle(a, key)), "_"), type_mangle(a, val));
	t->param = key->param || val->param;
	if (!t->param) {
		*map_tail = t;
		map_tail = &t->mnext;
	} else {
		t->mnext = pmap_head;
		pmap_head = t;
	}
	return t;
}

struct type *type_map_first(void) { return map_head; }

/* id[T]: a word (slot, generation) naming an entry of a slab[T]; distinct
 * per T, not a number (no arithmetic), but u64(h) gives one */
struct type *type_id(struct arena *a, struct type *elem)
{
	if (!elem->idt) {
		struct type *t = ARENA_NEW(a, struct type);

		t->kind = TY_ID;
		t->elem = elem;
		t->name = concat(a, concat(a, "id[", elem->name), "]");
		t->cname = "uint64_t";
		t->param = elem->param;
		elem->idt = t;
	}
	return elem->idt;
}

/* slab[T]: the map machinery without a hash index, keyed by id[T] (the
 * handle names the slot); its own C name, as cell's */
struct type *type_slab(struct arena *a, struct type *val)
{
	struct type *t;

	for (t = val->param ? pmap_head : map_head; t; t = t->mnext)
		if (t->slab && t->elem == val)
			return t;
	t = ARENA_NEW(a, struct type);
	t->kind = TY_MAP;
	t->slab = 1;
	t->key = type_id(a, val);
	t->elem = val;
	t->name = concat(a, concat(a, "slab[", val->name), "]");
	t->cname = concat(a, concat(a, MAP_PREFIX, "slab_"), type_mangle(a, val));
	t->param = val->param;
	if (!t->param) {
		*map_tail = t;
		map_tail = &t->mnext;
	} else {
		t->mnext = pmap_head;
		pmap_head = t;
	}
	return t;
}

/* const []T: read-only, deeply (a slice element is made const too), with the
 * C type of []T for the same element, whose helpers it shares; not on the
 * slice list (the []T it shares with is) */
struct type *type_cslice(struct arena *a, struct type *elem)
{
	if (elem->kind == TY_SLICE && !elem->ro)
		elem = type_cslice(a, elem->elem);
	if (!elem->cslc) {
		struct type *w = type_slice(a, elem), *t = ARENA_NEW(a, struct type);

		t->kind = TY_SLICE;
		t->ro = 1;
		t->elem = elem;
		t->name = concat(a, "read-only []", elem->kind == TY_SLICE && elem->ro ? elem->name + strlen("read-only ") : elem->name); /* deep */
		t->cname = w->cname;
		t->param = elem->param;
		elem->cslc = t;
	}
	return elem->cslc;
}

/* cell[T]: the map machinery with one slot, keyed by true; its own name and
 * C name ("cell" is no key type's mangling), so not the same type as a
 * map[bool]T */
struct type *type_cell(struct arena *a, struct type *val)
{
	struct type *t;

	for (t = val->param ? pmap_head : map_head; t; t = t->mnext)
		if (t->cell && !t->slab && t->elem == val)
			return t;
	t = ARENA_NEW(a, struct type);
	t->kind = TY_MAP;
	t->cell = 1;
	t->key = &ty_bool;
	t->elem = val;
	t->name = concat(a, concat(a, "cell[", val->name), "]");
	t->cname = concat(a, concat(a, MAP_PREFIX, "cell_"), type_mangle(a, val));
	t->param = val->param;
	if (!t->param) {
		*map_tail = t;
		map_tail = &t->mnext;
	} else {
		t->mnext = pmap_head;
		pmap_head = t;
	}
	return t;
}

static struct type *chan_head, **chan_tail = &chan_head, *pchan_head;

struct type *type_chan(struct arena *a, struct type *elem)
{
	struct type *t;

	struct type *v, *w = writable(a, elem);

	for (t = elem->param ? pchan_head : chan_head; t; t = t->cnext) {
		if (t->elem == elem)
			return t;
		for (v = t->vnext; v; v = v->vnext)
			if (v->elem == elem)
				return v;
	}
	if (!elem->param && w != elem) { /* of a marked fn type: a twin */
		struct type *wc = type_chan(a, w);

		t = ARENA_NEW(a, struct type);
		*t = *wc;
		t->elem = elem;
		t->name = concat(a, concat(a, "chan[", elem->name), "]");
		t->cnext = NULL;
		t->ptr = t->slc = t->opt = t->res = NULL;
		return twin_of(t, wc);
	}
	t = ARENA_NEW(a, struct type);
	t->kind = TY_CHAN;
	t->elem = elem;
	t->name = concat(a, concat(a, "chan[", elem->name), "]");
	t->cname = concat(a, CHAN_PREFIX, type_mangle(a, elem));
	t->param = elem->param;
	if (!t->param) {
		*chan_tail = t;
		chan_tail = &t->cnext;
		/* what its send and recv give (!, !?T): their wrappers name them */
		type_result(a, type_option(a, elem));
		type_result(a, &ty_void);
	} else {
		t->cnext = pchan_head;
		pchan_head = t;
	}
	return t;
}

struct type *type_chan_first(void) { return chan_head; }

static int same_params(const struct type *t, struct type **params, int n)
{
	int i;

	for (i = 0; i < n && t->params[i] == params[i]; i++) {
	}
	return i == n;
}

struct type *type_fn(struct arena *a, struct type **params, int n, struct type *ret)
{
	struct type *t;
	char buf[32];
	const char *name;
	int i;

	int param = ret->param;

	for (i = 0; i < n; i++)
		param |= params[i]->param;
	for (t = param ? pfn_head : fn_head; t; t = t->fnext) {
		struct type *v;

		if (t->elem == ret && t->nparams == n && same_params(t, params, n))
			return t;
		for (v = t->vnext; v; v = v->vnext) /* twins (of marked parameters) */
			if (!v->marked && !v->nowait && v->elem == ret && v->nparams == n && same_params(v, params, n))
				return v;
	}
	if (!param) { /* a parameter or result of a marked fn type: the twin of the emitted fn type */
		struct type *ws[64], *wr = writable(a, ret), *w;
		int diff = wr != ret;

		for (i = 0; i < n && i < 64; i++)
			diff |= (ws[i] = writable(a, params[i])) != params[i];
		if (diff && n <= 64) {
			w = type_fn(a, ws, n, wr);
			t = ARENA_NEW(a, struct type);
			*t = *w;
			t->elem = ret;
			t->params = arena_alloc(a, (size_t)(n ? n : 1) * sizeof *t->params);
			name = "fn(";
			for (i = 0; i < n; i++) {
				t->params[i] = params[i];
				name = concat(a, concat(a, name, i ? ", " : ""), params[i]->name);
			}
			name = concat(a, name, ")");
			t->name = ret != &ty_void ? concat(a, concat(a, name, " "), ret->name) : name;
			t->fnext = NULL;
			t->ptr = t->slc = t->opt = t->res = NULL;
			return twin_of(t, w);
		}
	}
	t = ARENA_NEW(a, struct type);
	t->kind = TY_FN;
	t->elem = ret;
	t->nparams = n;
	t->params = arena_alloc(a, (size_t)(n ? n : 1) * sizeof *t->params);
	name = "fn(";
	for (i = 0; i < n; i++) {
		t->params[i] = params[i];
		name = concat(a, concat(a, name, i ? ", " : ""), params[i]->name);
	}
	name = concat(a, name, ")");
	if (ret != &ty_void)
		name = concat(a, concat(a, name, " "), ret->name);
	t->name = name;
	snprintf(buf, sizeof buf, "gxr_fn_%d", fn_count++);
	t->cname = concat(a, buf, "");
	t->param = ret->param;
	for (i = 0; i < n; i++)
		t->param |= params[i]->param;
	if (!t->param) {
		*fn_tail = t;
		fn_tail = &t->fnext;
	} else {
		t->fnext = pfn_head;
		pfn_head = t;
	}
	return t;
}

struct type *type_fn_first(void) { return fn_head; }

/* t, a fn type (marked or not), that never waits: a twin with the same C
 * type, the same marks, named "nowait fn(...)" */
struct type *type_fn_nowait(struct arena *a, struct type *t)
{
	struct type *b = t->fbase ? t->fbase : t, *v, *n;

	if (t->nowait)
		return t;
	for (v = b->vnext; v; v = v->vnext)
		if (v->nowait && v->marked == t->marked && v->elem == t->elem && v->nparams == t->nparams &&
		    same_params(v, t->params, t->nparams) && (!t->marked || (v->mbase == t->mbase && v->pmut == t->pmut &&
		    v->pinto == t->pinto && v->pkeep == t->pkeep && v->wctx == t->wctx)))
			return v;
	n = ARENA_NEW(a, struct type);
	*n = *t;
	n->nowait = 1;
	if (!t->marked)
		n->mbase = t; /* (fn_fits compares bases: a marked type's mbase, an unmarked one itself) */
	n->name = concat(a, "nowait ", t->name);
	n->fnext = NULL;
	n->ptr = n->slc = n->opt = n->res = NULL;
	return twin_of(n, b);
}

struct type *type_fn_marked(struct arena *a, struct type **params, int n, struct type *ret, unsigned long long pmut,
                            unsigned long long pinto, unsigned long long pkeep, unsigned long long prel, int wctx)
{
	struct type *b = type_fn(a, params, n, ret), *t;
	const char *name;
	int i;

	pmut &= prel; /* (every one written and the context: what the unmarked type says, but named so) */
	pinto &= pmut;
	for (t = (b->fbase ? b->fbase : b)->vnext; t; t = t->vnext)
		if (t->marked && !t->nowait && t->mbase == b && t->pmut == pmut && t->pinto == pinto && t->pkeep == pkeep &&
		    t->wctx == wctx)
			return t;
	t = ARENA_NEW(a, struct type);
	*t = *b;
	t->marked = 1;
	t->mbase = b;
	t->pmut = pmut;
	t->pinto = pinto;
	t->pkeep = pkeep;
	t->prel = prel;
	t->wctx = wctx;
	t->fnext = NULL;
	t->ptr = t->slc = t->opt = t->res = NULL;
	name = wctx == 2 ? "fn (into)(" : wctx ? "fn (mut)(" : "fn(";
	for (i = 0; i < n; i++)
		name = concat(a, concat(a, concat(a, concat(a, name, i ? ", " : ""), i < 64 && (pkeep >> i & 1) ? "keep " : ""),
		                        i < 64 && (pinto >> i & 1) ? "into " : i < 64 && (pmut >> i & 1) ? "mut " : ""),
		              params[i]->name);
	name = concat(a, name, ")");
	t->name = ret != &ty_void ? concat(a, concat(a, name, " "), ret->name) : name;
	return twin_of(t, b->fbase ? b->fbase : b);
}

/* type_source: the references a value of t may hold, into refs (wild: may
 * hold any). Twins (const &T, const []T) are the same reference as their
 * writable forms: ref_same compares through them. */
enum { MAX_REFS = 64 };
struct refs { const struct type *t[MAX_REFS]; int n, wild; const struct type *seen[MAX_REFS]; int nseen; };

static int ref_same(const struct type *a, const struct type *b)
{
	if (a == b)
		return 1;
	if (a->kind != b->kind)
		return 0;
	if (a->kind == TY_PTR || a->kind == TY_SLICE) /* const twins: the same C type */
		return ref_same(a->elem, b->elem);
	return 0;
}

static void ref_add(struct refs *r, const struct type *t)
{
	int i;

	for (i = 0; i < r->n; i++)
		if (ref_same(r->t[i], t))
			return;
	if (r->n == MAX_REFS)
		r->wild = 1;
	else
		r->t[r->n++] = t;
}

static void refs_of(struct refs *r, const struct type *t)
{
	const struct field *f;
	int i;

	if (!t || r->wild)
		return;
	for (i = 0; i < r->nseen; i++)
		if (r->seen[i] == t)
			return;
	if (r->nseen == MAX_REFS) {
		r->wild = 1;
		return;
	}
	r->seen[r->nseen++] = t;
	switch (t->kind) {
	case TY_PTR:
		if (t->elem->kind == TY_VOID || t->elem->kind == TY_CNAME)
			r->wild = 1; /* &void, &C.T: what C points at */
		ref_add(r, t);
		refs_of(r, t->elem);
		return;
	case TY_SLICE: case TY_CHAN:
		ref_add(r, t);
		refs_of(r, t->elem);
		return;
	case TY_MAP:
		ref_add(r, t);
		refs_of(r, t->key);
		refs_of(r, t->elem);
		return;
	case TY_OPTION: case TY_RESULT:
		refs_of(r, t->elem);
		return;
	case TY_STRUCT: case TY_ENUM:
		for (f = t->fields; f; f = f->next)
			refs_of(r, f->type);
		return;
	case TY_FN: case TY_IFACE: case TY_PARAM: case TY_CNAME:
		r->wild = 1;
		return;
	default: /* numbers, strings (immutable), handles */
		return;
	}
}

int type_source(const struct type *p, const struct type *r)
{
	static struct refs a, b;
	int i, j;

	memset(&a, 0, sizeof a);
	memset(&b, 0, sizeof b);
	refs_of(&a, p);
	refs_of(&b, r);
	if (!(a.n || a.wild) || !(b.n || b.wild))
		return 0;
	if (a.wild || b.wild)
		return 1;
	for (i = 0; i < a.n; i++)
		for (j = 0; j < b.n; j++)
			if (ref_same(a.t[i], b.t[j]))
				return 1;
	return 0;
}

int type_comparable(const struct type *t)
{
	const struct field *f;

	switch (t->kind) {
	case TY_BOOL: case TY_INT: case TY_FLOAT: case TY_DEC: case TY_STRING: case TY_PTR: case TY_FN: case TY_ID:
		return 1;
	case TY_PARAM:
		return t->constraint != 0; /* every constraint implies == */
	case TY_OPTION:
		return t->elem->kind == TY_PTR || t->elem->kind == TY_ID; /* ?&T, ?id[T]: one word each */
	case TY_STRUCT:
		for (f = t->fields; f; f = f->next)
			if (!type_comparable(f->type))
				return 0;
		return 1;
	case TY_ENUM:
		for (f = t->fields; f; f = f->next)
			if (f->type != &ty_void && !type_comparable(f->type))
				return 0;
		return 1;
	default:
		return 0;
	}
}

static uint64_t umax(int bits)
{
	return bits >= 64 ? UINT64_MAX : ((uint64_t)1 << bits) - 1;
}

int type_fits(const struct type *t, uint64_t v, int neg)
{
	if (t->kind != TY_INT)
		return 0;
	if (!t->is_signed)
		return neg ? v == 0 : v <= umax(t->bits);
	return neg ? v <= umax(t->bits - 1) + 1 : v <= umax(t->bits - 1);
}

static unsigned digit(char ch)
{
	if (ch >= '0' && ch <= '9')
		return (unsigned)(ch - '0');
	return (unsigned)((ch | 0x20) - 'a' + 10);
}

int int_lit_value(const char *s, uint64_t *out)
{
	uint64_t v = 0;
	unsigned base = 10;

	if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
		base = 16;
		s += 2;
	} else if (s[0] == '0' && (s[1] == 'b' || s[1] == 'B')) {
		base = 2;
		s += 2;
	} else if (s[0] == '0' && (s[1] == 'o' || s[1] == 'O')) {
		base = 8;
		s += 2;
	}
	for (; *s; s++) {
		unsigned d = digit(*s);

		if (v > (UINT64_MAX - d) / base)
			return 0;
		v = v * base + d;
	}
	*out = v;
	return 1;
}

/* c = c * m + add over 4 limbs; 1 on overflow */
static int lit_muladd(uint32_t c[4], uint32_t m, uint32_t add)
{
	uint64_t carry = add;
	int i;

	for (i = 0; i < 4; i++) {
		uint64_t x = (uint64_t)c[i] * m + carry;

		c[i] = (uint32_t)x;
		carry = x >> 32;
	}
	return carry != 0 || c[3] != 0;
}

int dec_lit_value(const char *text, uint32_t out[3], int *scale)
{
	uint32_t c[4] = { 0, 0, 0, 0 };
	const char *p = text;
	int s = 0, frac = 0, e = 0, eneg = 0;
	uint64_t v;

	if (p[0] == '0' && (p[1] == 'x' || p[1] == 'X' || p[1] == 'b' || p[1] == 'B' || p[1] == 'o' || p[1] == 'O')) {
		if (!int_lit_value(text, &v))
			return 0;
		c[0] = (uint32_t)v;
		c[1] = (uint32_t)(v >> 32);
	} else {
		for (; *p && *p != 'e' && *p != 'E'; p++) {
			if (*p == '.') {
				frac = 1;
				continue;
			}
			if (lit_muladd(c, 10u, (uint32_t)(*p - '0')))
				return 0;
			s += frac;
		}
		if (*p) { /* the exponent */
			p++;
			if (*p == '-' || *p == '+')
				eneg = *p++ == '-';
			for (; *p; p++)
				if ((e = e * 10 + (*p - '0')) > 1000)
					return 0;
			s += eneg ? e : -e;
		}
	}
	for (; s < 0; s++)
		if (lit_muladd(c, 10u, 0))
			return 0;
	while (s > 28) { /* trailing zeros beyond 28 places are fine */
		uint64_t r = 0;
		uint32_t q[4];
		int i;

		for (i = 3; i >= 0; i--) {
			uint64_t x = r << 32 | c[i];

			q[i] = (uint32_t)(x / 10);
			r = x % 10;
		}
		if (r)
			return 0;
		memcpy(c, q, sizeof q);
		s--;
	}
	out[0] = c[0];
	out[1] = c[1];
	out[2] = c[2];
	*scale = s;
	return 1;
}

uint64_t char_lit_value(const char *s)
{
	const char *p = s + 1;

	if (*p != '\\')
		return (unsigned char)*p;
	switch (p[1]) {
	case 'n': return '\n';
	case 't': return '\t';
	case 'r': return '\r';
	case '0': return 0;
	case 'x': return digit(p[2]) * 16 + digit(p[3]);
	default:  return (unsigned char)p[1]; /* \\ \' \" \$ */
	}
}
