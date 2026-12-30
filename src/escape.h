#ifndef ESCAPE_H
#define ESCAPE_H
#include "check.h"

struct checker; /* check.c */

/* The escape walk: run esc_fn over every function with report = 0 until
 * nothing changes (the summaries), then once more with report = 1. The
 * fields are grouped by the file that owns them: the walk itself
 * (escape.c), growth (esc_grow.c), exclusivity (esc_excl.c), waits
 * (esc_wait.c). */
struct esc {
	struct checker *c; /* for cerr */
	struct arena *a;
	struct sym *fn; /* function being walked */
	struct node *fnode;
	int depth;      /* pool depth */
	int task_pool;  /* walking a spawn: the depth of the pool its task is a call in (the taskgroup's + 1), else 0 */
	int report;     /* 0: compute summaries only; 1: report errors */
	int changed;
	/* growth (esc_grow.c): arenas that grow, see note_alloc */
	struct lframe {
		const struct node *n;    /* a loop around what is being walked */
		int counts;              /* without a bound, outside every pool: it can grow */
		const struct node *site; /* the first allocation that counts toward it */
		int left;                /* enclosing blocks that leave it (see block_exit) */
		int fixed;               /* a range to a constant: repeats the same work a set number of times */
	} loops[64];
	int nloops;
	const struct node *kept; /* the argument of push / extend being walked: kept, not garbage */
	const struct node *scratch; /* print's interpolation: made in its scratch arena, not here */
	int failing;             /* only on the way to a failing return: the caller sees it on failure */
	int dying;               /* only on the way to panic or exit: no caller sees it */
	const struct node *or_call; /* f() of f() or { }, its block next: what f makes to fail is made there */
	struct iter {            /* exclusivity (esc_excl.c, stage E): a loop over a map or slice read in place, around the walk */
		const struct sym *root;  /* the collection's path: its variable, then .f and [] (path_of) */
		char path[128];
		const struct node *n;
	} iters[16];
	int niters;
	/* share (escape.c): while collecting, aval's pm walk lists the locals it reads here */
	int collecting;
	struct sym **vars;
	int nvars, cvars;
	/* waits (esc_wait.c) */
	const struct node *selop; /* a select arm's operation being walked: it waits only as the select does */
	const struct node *nowait; /* the nowait fn or block being walked (reported where it would wait) */
};

void esc_fn(struct esc *s, struct node *fn);
void esc_what(const struct node *e, char *buf, size_t n); /* what allocates at e, in words */
void esc_noalloc(struct esc *s, struct node *fn);         /* noalloc kept, after the report walk */
void esc_into(struct esc *s, struct node *fn);            /* what it makes, stored only through into */
void alloc_report(FILE *o, const struct node *root);      /* gxc -a */
void wait_report(FILE *o, const struct node *root);       /* gxc -w */
void effect_report(FILE *o, const struct node *root);     /* gxc -e */
extern const char *store_list; /* gxc -j: list the report walk's stores in this, the main file (esc_store.c) */
const struct node *mut_param(const struct node *fn);     /* its first mut parameter or receiver */
int is_pure(const struct node *fn);                       /* no effect, no mut parameter (esc_pure.c) */
extern struct sym *all_fns; /* the checker's function list, set before the walk */
extern struct sym *all_methods; /* and its methods (linked by next) */

/* From check.c. */
_Noreturn void cerr(struct checker *c, const struct node *at, const char *code, const char *fmt, ...);
void cerr_go(struct checker *c, const struct node *at, const char *code, const char *fmt, ...);
void cerr_go_fn(void);
void cwarn(const struct node *at, const char *code, const char *fmt, ...);
void cwarn_unneeded(const struct node *at, const char *code, const char *fmt, ...); /* printed only if no errors */
void cnote(const struct node *at, const char *fmt, ...); /* printed after the next error */
/* parameter or receiver p written with mark add (mut, into or keep) beside the marks it has, in
 * their order, for a note: "keep mut n &Node" (a static buffer, one of four) */
const char *marks_decl(const struct node *p, const char *add);
int mkmuted(const char *name); /* GXC_MUTATE_MARKS=name: that marks rule switched off (TESTING 9) */
extern int esc_rule;   /* the rule (INVARIANTS 3) of the escape error being reported, or 0 */
int marks_exempt(const struct type *u); /* a parameter type left writable without mut */
/* What a value of a type holds (tclass.c): one question each */
enum tfact { TH_REGION, TH_REFS, TH_SPTR, TH_REF, TH_OWNED, TH_SLAB, TH_LIST, TH__COUNT };
int tholds(const struct type *t, enum tfact q);
int esc_region(const struct type *t);   /* t's values may point into an arena */
int keep_relevant(const struct type *t); /* a keep mark matters on a parameter of type t */
const struct sym *addr_root(const struct node *a);
int has_ref(const struct type *t);
int has_sptr(const struct type *t);
int is_ptropt(const struct type *t);
int is_sptr(const struct type *t);
int is_valopt(const struct type *t);
/* the type a !T call gives (T), else t */
const struct type *res_value(const struct type *t);
int is_voidp(const struct type *t);

#endif
