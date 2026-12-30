#ifndef TYPES_H
#define TYPES_H
#include <stddef.h>
#include <stdint.h>
#include "arena.h"

#define SLICE_PREFIX "gxr_slice_"
#define MAP_PREFIX "gxr_map_"
#define CHAN_PREFIX "gxr_chan_"

enum type_kind {
	TY_VOID, TY_BOOL, TY_INT, TY_FLOAT, TY_STRING, TY_PTR, TY_CNAME, TY_STRUCT, TY_SLICE, TY_MAP, TY_CHAN, TY_DEC,
	TY_ENUM, /* a sum type: fields are the variants, typed by their payload struct (void: none) */
	TY_FN,   /* fn(params) elem: a function value (a C function pointer) */
	TY_RESULT, TY_OPTION, /* !T / ?T: function return types only; elem may be void for ! */
	TY_PARAM,  /* a type parameter (T in a generic's body, checked once for every T) */
	TY_ERROR, TY_NONE,    /* the types of error(...) and none: only valid in return */
	TY_ID,     /* id[T]: a handle to an entry of a slab[T] (slot and generation; C uint64_t) */
	TY_IFACE   /* interface I { fn m(...) R }: a &T whose type has the methods, and its methods'
	              table (fields: the methods, each typed fn(params) R without the receiver) */
};

struct field {
	const char *name;
	struct type *type;
	struct field *next;
	const struct node *decl; /* an interface's method: its declaration, for notes; else NULL */
};

/* Types are interned: equal types are the same object, so compare pointers.
 * The caches and intern lists are process-global: one compilation per
 * process, and the arena must outlive all use of types. */
struct type {
	enum type_kind kind;
	int bits;             /* TY_INT, TY_FLOAT */
	int is_signed;        /* TY_INT */
	const char *name;     /* G spelling: "int", "&C.char", "!int", "Point", "[]int" */
	const char *cname;    /* C spelling of non-pointer types: "int32_t", "gxs_Point", "gxr_slice_i32", "struct tm" */
	struct type *elem;    /* TY_PTR, TY_SLICE, TY_RESULT, TY_OPTION, TY_CHAN; TY_MAP: the value type */
	struct type *key;     /* TY_MAP */
	int cell;             /* TY_MAP: cell[T], a map with one slot (key bool) that only get() and set() reach */
	int slab;             /* TY_MAP: slab[T], keyed by id[T] (no hash: the handle names the slot) */
	int ro;               /* TY_SLICE: const []T, read-only (deep: its slice elements are const too); the
	                         C type of []T with the same elem, so []T converts to it for free;
	                         TY_PTR: const &T, nothing written through it (the C type of &T) */
	struct type *cslc;    /* cached const []this */
	struct type *cptr;    /* cached const &this */
	int list;             /* TY_PTR: list[T] (elem []T): a growable list, a reference to a slice header made
	                         in an arena (with its arena); the C type of &[]T, a G type of its own */
	struct type *lst;     /* TY_SLICE: cached list[elem] */
	struct type *clst;    /* TY_SLICE: cached const list[elem] */
	struct type *twin;    /* TY_SLICE of a const element ([]const []U, []const &T): the slice of the same C
	                         type ([][]U, []&T), on the slice list where this one isn't */
	struct type *tnext;   /* twins, in creation order */
	struct type *ptr;     /* cached &this */
	struct type *slc;     /* cached []this */
	struct type *res;     /* cached !this */
	struct type *opt;     /* cached ?this */
	struct type *idt;     /* cached id[this] */
	struct type *next;    /* TY_CNAME intern list */
	struct type *wnext;   /* result/option list, in creation order */
	struct type *lnext;   /* slice list, in creation order (element slices first) */
	struct type *mnext;   /* map list, in creation order */
	struct type *cnext;   /* chan list, in creation order */
	struct type **params; /* TY_FN */
	int nparams;          /* TY_FN */
	int nowait;           /* TY_FN: never waits (a nowait fn's type, nowait fn(...) as a type):
	                       * a twin of the type without it (mbase), which it converts to, never back */
	int marked;           /* TY_FN written: writes only where pmut and
	                         wctx say; unmarked, every parameter and the context are written */
	unsigned long long pmut; /* TY_FN marked: bit i, parameter i may be written through */
	unsigned long long pinto; /* TY_FN marked: bit i, data the function makes may be stored through parameter i */
	unsigned long long pkeep; /* TY_FN marked: bit i, parameter i may be kept (stored past the call) or returned */
	unsigned long long prel; /* TY_FN: bit i, a mark on parameter i matters (it can be written through) */
	int wctx;             /* TY_FN marked: calling it may write what it is bound to (fn (mut)(...)); 2: and
	                         store data it makes there (fn (into)(...)) */
	struct type *mbase;   /* TY_FN marked: the unmarked G type of the same parameters and result */
	struct type *fbase;   /* a type of the same C type that is emitted (a marked fn type's unmarked one, a
	                         map, chan, option or fn of such a type): this one shares its cname, off the lists */
	struct type *vnext;   /* fbase's variants, and twins of maps, chans and fns */
	struct type *fnext;   /* TY_FN list, creation order */
	int sort;             /* TY_SLICE: sort helper needed (1: with a less function, 2: the default order too) */
	struct field *fields; /* TY_STRUCT, declaration order; TY_CNAME: the declared C fields */
	int cstruct;          /* TY_CNAME: declared with struct C.name / type C.name struct */
	struct type *sig;     /* TY_CNAME declared with type C.name fn(...): the TY_FN it stands for */
	int mod;              /* TY_STRUCT, TY_ENUM, declared TY_CNAME: the module (source file) declaring it */
	struct type *snext;   /* struct list, dependencies first */
	int state;            /* TY_STRUCT: ordering walk (0 new, 1 visiting, 2 done) */
	int edone;            /* emitter: definition written */
	int boolbytes;        /* emitter: its bools (fields, an option's ok and value) as uint8_t: reached by value
	                       * from an enum variant's payload, whose bytes another variant may hold. gcc 14
	                       * (-O1, ssa-phiopt) loads such a bool before checking the tag and takes it as 0 or 1 */
	int param;            /* a TY_PARAM, or built from one: checking only, never emitted */
	int constraint;       /* TY_PARAM: enum constraint (check.c) */
	struct type *iface;   /* TY_PARAM: the interface constraining it ([W: Writer]), or NULL */
	void *gen;            /* TY_STRUCT: the generic it instantiates (struct generic, check.c) */
	struct type **targs;  /* its type arguments */
	int ntargs;
};

extern struct type ty_void, ty_bool, ty_i8, ty_i16, ty_i32, ty_i64,
	ty_u8, ty_u16, ty_u32, ty_u64, ty_usize, ty_f32, ty_f64, ty_decimal, ty_string,
	ty_error, ty_none;
/* int is i64 (one type, two names): the length and index type */
#define ty_int ty_i64

struct builtin { const char *name; struct type *type; };
extern const struct builtin builtins[];
extern const size_t n_builtins;

struct type *type_ptr(struct arena *a, struct type *elem);
struct type *type_slice(struct arena *a, struct type *elem);
struct type *type_cname(struct arena *a, const char *name);
struct type *type_result(struct arena *a, struct type *elem);
struct type *type_option(struct arena *a, struct type *elem);
struct type *type_wrapped_first(void);  /* all !T/?T types, creation order, via wnext */
struct type *type_slice_first(void);    /* all []T types, creation order, via lnext */
struct type *type_map(struct arena *a, struct type *key, struct type *val);
struct type *type_map_first(void);      /* all map[K]V types, creation order, via mnext */
struct type *type_cell(struct arena *a, struct type *val); /* cell[T]: a TY_MAP with cell set, on the same list */
struct type *type_id(struct arena *a, struct type *elem);   /* id[T] */
struct type *type_slab(struct arena *a, struct type *val);  /* slab[T]: a TY_MAP with slab set, keyed by id[T] */
struct type *type_cslice(struct arena *a, struct type *elem); /* const []T: a TY_SLICE with ro set, off the list */
struct type *type_cptr(struct arena *a, struct type *elem);   /* const &T: a TY_PTR with ro set */
struct type *type_list(struct arena *a, struct type *elem);   /* list[T]: a TY_PTR with list set, elem []T */
struct type *type_clist(struct arena *a, struct type *elem);  /* const list[T]: and ro set */
/* a pointer of t's kind (&U, const &U, list[U], const list[U]: elem e) to e, read-only if ro */
struct type *type_ptr_as(struct arena *a, const struct type *t, struct type *e, int ro);
struct type *type_twin_first(void); /* slices that share another's C type (twin set) */
struct type *type_chan(struct arena *a, struct type *elem);
struct type *type_chan_first(void);     /* all chan[T] types, creation order, via cnext */
struct type *type_fn(struct arena *a, struct type **params, int n, struct type *ret);
/* the fn type that writes only through the parameters in pmut (of prel, those where it matters), stores
 * data it makes only through those in pinto (of pmut), keeps or returns only those in pkeep and, if
 * wctx, writes its context (2: stores there):
 * */
struct type *type_fn_marked(struct arena *a, struct type **params, int n, struct type *ret, unsigned long long pmut,
                            unsigned long long pinto, unsigned long long pkeep, unsigned long long prel, int wctx);
struct type *type_fn_first(void);       /* all fn types, creation order, via fnext */
struct type *type_fn_nowait(struct arena *a, struct type *t); /* t's nowait twin (t if it is one) */
struct type *type_struct(struct arena *a, const char *name); /* fields filled in by the checker */
struct type *type_param(struct arena *a, const char *name, int constraint);
void type_struct_order(struct type *t); /* append to the dependency-ordered list */
/* The built-in error types (made by the checker; NULL arena once made) */
struct type *type_error_kind(struct arena *a);  /* enum ErrorKind */
struct type *type_error_value(struct arena *a); /* struct Error { kind ErrorKind, code int, msg string } */
extern const char *const error_kinds[];         /* ErrorKind's variants, in order, NULL-terminated */
struct type *type_struct_first(void);   /* structs, dependencies first, via snext */
int type_comparable(const struct type *t); /* == and != apply (structs: every field) */
int type_fits(const struct type *t, uint64_t v, int neg); /* literal (negated if neg) fits t */
int int_lit_value(const char *text, uint64_t *out);       /* lexer-validated text; 0 on overflow */
uint64_t char_lit_value(const char *text);                /* text includes the quotes */
/* A number literal's exact decimal value: coefficient c (96 bits, least
 * significant limb first) and scale; 0 if it needs more than 96 bits or
 * more than 28 places. */
int dec_lit_value(const char *text, uint32_t c[3], int *scale);

/* (a result is what you gave it, as you gave it): can a value of type p hold a pointer,
 * slice, map or channel that a value of type r may hold (the same one, read
 * only or not)? Then a parameter of type p is a source of a result of type
 * r: the result may come from it, and is as writable as its argument.
 * Function, interface, &void and C pointer types, and type parameters, may
 * hold anything. */
int type_source(const struct type *p, const struct type *r);

/* A C-identifier-safe spelling of t, used in generated names. */
const char *type_mangle(struct arena *a, const struct type *t);

#endif
