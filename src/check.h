#ifndef CHECK_H
#define CHECK_H
#include "arena.h"
#include "ast.h"
#include "types.h"

enum sym_kind { SYM_VAR, SYM_FN, SYM_CFN, SYM_TYPE, SYM_BUILTIN, SYM_CCONST, SYM_CONST, SYM_MODULE,
                SYM_TABLE /* const K = [...]: a const []T emitted as static data */ };

/* a place a function allocates in its caller's arena (gxc -a, noalloc, hovers) */
struct asite {
	const struct node *at;
	int failing; /* only on the way to return error(...) */
	int loop;    /* inside a loop of the function's: once per iteration */
	int kept;    /* pushed onto a slice: kept, not garbage (the growth warning skips it) */
	struct asite *next;
};

/* why a function has an effect (waits, effect): the first place in it, the function called there
 * (NULL: a root) and, for a root, what it is in words */
struct cause {
	const struct node *at;
	const struct sym *via;
	const char *what;
};

struct sym {
	enum sym_kind kind;
	const char *name;
	struct type *type;  /* VAR: its type; FN/CFN/BUILTIN: return type; TYPE: the type; CONST: NULL if untyped */
	struct node *decl;  /* LET/PARAM/FOR or FN/CFN/CONST node; NULL for builtins */
	struct node *cval;  /* CONST: the folded value as a literal (copied at each use) */
	int is_mut;
	int pool;           /* VAR: pool depth of the declaration (0: outside pools) */
	int group;          /* VAR: group blocks around the declaration */
	int fresh;          /* VAR: initialized with a slice literal */
	int reassigned;     /* VAR: the target of a whole `x = v` somewhere */
	int mut_used;       /* VAR: a mut parameter used as one: written through, reassigned, a
	                       writing method called on it, or read whole (with what can be written) where a
	                       read-only value wouldn't do; else gxc warns that mut isn't needed */
	struct node *elemof; /* VAR: for [i,] mut x in xs: x is xs[i] (the checker writes each use so) */
	struct sym *alias;  /* VAR: bound in place to part of this variable (for x in v, a match arm on v,
	                       if x := v.f, x := v.f): its uses as a writer are v's (mut_used) */
	const struct sym *xroot; /* VAR bound in place (alias): the variable and path it names, for stage E's */
	const char *xpath;       /* checks (esc_excl.c path_of); NULL: not known, the whole of alias */
	int modified;       /* VAR: changed itself somewhere (x = v, x.f = v, x++, x.push(v)...), not only what
	                       it points to: with &x taken, the emitter's test for a binding that can change */
	int addr_taken;     /* VAR: &x appears somewhere; FN: used as a value */
	int bound;          /* FN: bind(f, x) (or a method value) appears somewhere */
	int amp_taken;      /* VAR: &x itself (or a &T method on x itself) appears somewhere: not
	                       &x[i]; something else may then reach x's header */
	int reads;          /* VAR: uses other than as the target of a whole `x = v` (C blocks count) */
	struct sym *allnext; /* FN: the list of all G functions (checker's c->fns) */
	uint64_t stores;    /* FN: parameters it may store region values through (bit i: parameter i,
	                       the receiver first) */
	uint64_t *ssrc;     /* FN: per parameter i it stores through (64 entries, or NULL): the
	                       parameters whose data it may store there */
	uint64_t sfresh;    /* FN: parameters it may store data it makes itself through */
	const struct node **sat; /* FN: per parameter it stores through (64 entries, or NULL): where
	                       it first does, and where it first stores data it makes, for notes */
	const struct node **sfat;
	uint64_t dmask;     /* VAR: parameters whose memory the references in it may reach */
	uint64_t vmask;     /* VAR: parameters whose data was stored into its memory */
	int vfresh;         /* VAR: may hold data the function made (not a parameter's, not static) */
	struct sym *ring;   /* VAR: the next local linked with it (escape.c share), NULL: none */
	uint64_t wmask;     /* VAR: the same for memory it can write: not through strings (parallel) */
	int oknown;         /* VAR: bound where the escape walk saw what it holds (escape.c older_of) */
	int older;          /* VAR: what it holds may refer to memory it didn't make itself, or that something
	                       else may reach (rule 23, the finer rule); only meaningful with oknown */
	int oblind;         /* FN: the walk met a value it can't say that of: every local counts as older */
	uint64_t keeps;     /* FN: pointer parameters it may store (bit i: parameter i, the receiver first) */
	uint64_t writes;    /* FN: parameters it may write memory through (assignment, push, map and
	                       channel operations, sort, through calls), for parallel */
	uint64_t rets;      /* FN: pointer parameters its result may point into */
	int rcopy;          /* FN: every return is a read copied out of an owner (a map, slab, cell or
	                       channel entry) of a type without references: its result is no argument's data */
	int rcopy_n, rcopy_bad; /* FN: this pass's returns, and those that weren't such reads */
	int rmade;          /* FN: every return gives a pointer, list, slice or map this call made in the arena
	                       it was called in (&T{...}, a literal, a local holding one, such a call): never
	                       a parameter's memory, C's or static (escape.c made_var) */
	int rmade_n, rmade_bad; /* FN: this pass's returns, and those that weren't such */
	uint64_t vrets;     /* FN: parameters (the receiver first) whose elements its result may be a view of
	                       (a list's, or a []T's): borrow.c */
	uint64_t psrc;      /* VAR: parameters a pointer in it may come from */
	int local_ptr;      /* VAR: may hold the address of a local variable */
	int cpool;          /* VAR: 1 + the depth of G memory a C pointer in it may come from
	                       (from cstr() / cptr()); 0: C memory only */
	int allocs;         /* FN: may allocate in its caller's arena (outside its own pools) */
	int fail_allocs;    /* FN: may, but only when it fails (on the way to return error(...)) */
	struct asite *asites; /* FN: where it does, in order (found by the escape report pass) */
	int grows;          /* FN: allocates there in a loop of its own (or calls one that does): how much
	                       depends on its input, so calling it repeatedly grows that arena */
	int spawned;        /* FN: started as a task somewhere */
	int waits;          /* FN: may wait, letting other tasks of its thread run: a
	                       root (yield, sleep, wait_*, a channel operation, select without
	                       default, spawn, a taskgroup's end, a call through a function or
	                       interface value) or a call of one that may; the escape walk's fixpoint */
	struct cause wait_why;      /* FN, waits: the first such place in it, and why */
	int effect;         /* FN: has an effect a caller can see (I/O, a C call, a wait, a write through a
	                       mut parameter) or calls one that may; 0: pure; the escape walk's fixpoint */
	struct cause effect_why;      /* FN, effect: the first such place in it, and why */
	int pushed;         /* VAR: pushed onto a slice (or extended): what it holds is kept */
	int ro;             /* VAR: bound to what was read through a const &T that can't be made const (a
	                       struct with a writable slice, an enum with a pointer...): a const place
	                       itself, read only in place, its parts const */
	int borrowed;       /* VAR: k or v of a loop over a map, holding strings or slices: the entry itself,
	                       read in place (each use copies what it takes out, as m[k] does) */
	int mod;            /* MODULE: the module it names (a source file index) */
	void *gen;          /* FN, TYPE: a generic function or struct (struct generic, check.c) */
	struct sym *next;
};

/* Resolves names and types, annotates n->ty / n->sym / n->aux; reports up to
 * 20 errors, then exits with status 1 if there were any. */
void check_file(struct arena *a, const char *path, struct node *root);
/* Set: check_file returns after type errors (skipping the pool checks) instead
 * of exiting, so tools (gxc -i) can use what was resolved. */
extern int check_lenient;
int check_lets(struct node ***lets, const struct node ***fns); /* the lets checked and their functions */
extern int check_quiet; /* report no errors (gxc -i after syntax errors) */
int check_errors(void); /* errors reported so far */
int check_uses_tasks(void); /* the program uses group, spawn, yield or sleep */
int check_uses_decimal(void); /* the program uses decimal */
int check_uses_flush(void); /* the program calls flush() */
int check_uses_blocking(void); /* the program calls a blocks function */
void check_note_blocking(void); /* the escape walk met such a call */
int check_uses_threads(void); /* the program uses parallel */
/* the result types parallel is used with, for the emitter's wrappers: n of
 * them */
struct type **check_parallel_types(int *n);
/* The once-checked copies of generic functions and methods (their bodies
 * typed with type parameters), for tools: linked through ->next. */
struct node *check_generic_bodies(void);
/* A type that became an interface somewhere (&T as I): the emitter writes
 * its table, ms[i] the method of t for I's i-th method */
struct ifimpl {
	struct type *t, *iface;
	struct sym **ms;
	int byval;            /* a T held inside the value (small, its methods on T), not a &T */
	struct ifimpl *next;
};
const struct ifimpl *check_ifimpls(void);
/* every interface type, in declaration order (for their C definitions) */
struct type *const *check_ifaces(int *n);
int leaves(const struct node *n); /* an if/match expression's arm that leaves: return, break, continue, panic, exit */

int is_owned(const struct type *t); /* holds strings or slices: what a map copies */

#endif
