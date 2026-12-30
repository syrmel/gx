#ifndef ESC_INT_H
#define ESC_INT_H
/* What the files of the escape pass share (escape.c, esc_call.c,
 * esc_wait.c, esc_excl.c, esc_grow.c, esc_sum.c, esc_store.c): the types of the walk, the entry
 * points each file gives the others, and the GXC_MUTATE switch. The pass
 * is one walk (esc_fn in escape.c) with one file per concern; the
 * concerns are the judgments of docs/project/INVARIANTS.md. */
#include "escape.h"
#include "util.h"

/* GXC_MUTATE=n (testing the tests, tests/mutate.sh): the escape error
 * numbered n below is not reported and the walk goes on, as if that rule
 * were missing (GXC_MUTATE=all: none is); gxc -P and the sanitizers must then catch what it let by. */
int muted(int id);
#define ecerr(id, ...) (muted(id) ? (void)0 : (esc_rule = (id), cerr_go(__VA_ARGS__)))

/* Where data stored somewhere comes from, in the function being walked:
 * its parameters (bit i: parameter i), or memory it makes (fresh). Neither:
 * static data. */
struct vsrc {
	uint64_t mask;
	int fresh;
};

/* How a refused store was made, for its message. Rows of the matrix of INVARIANTS section 6: what is
 * stored (a function value, a pointer, a value made in this pool, one from a deeper pool, or anything
 * through what the place holds) against how (into a place; an argument a callee keeps; data a callee makes). */
enum { ST_DIRECT, ST_KEEP, ST_INTO };

struct store_site {
	int how;
	int vd, lo;            /* hi of the value; lo of the place (of a call's argument: its own memory) */
	int fnval, ptr;        /* the place (a call's value: the argument) is a function value, holds a pointer */
	const char *name;      /* the place, or the memory given, for the message */
	const char *callee, *pi, *pj, *own; /* calls: the callee, its parameter stored through, the argument kept */
	int marked, may;       /* calls: keep is in the signature; the memory may (not does) outlive the pool */
};

/* A store, for do_store (esc_store.c). */
enum store_how {
	SH_ASSIGN, /* x = v, o.f = v, a[i] = v, m[k] = v: the value */
	SH_MAPKEY, /* m[p] = v: the pointer key */
	SH_PUSH,   /* push, insert */
	SH_EXTEND, /* extend: the elements */
	SH_SLAB,   /* a slab's add */
	SH_INTO,   /* data a callee makes, stored through an argument */
	SH_KEEP,   /* an argument a callee stores through another */
	SH_KEPT,   /* an argument a callee keeps */
	SH_SORT,   /* what sort's less stores */
	SH_TASK,   /* what a task is given */
	SH_LIT,    /* a literal's field or element */
	SH_HOLD,   /* no judgment: what an argument may come to hold of another */
};
enum {
	SF_NOJUDGE = 1,  /* nothing to judge */
	SF_NOLOCAL = 2,  /* no local check here (or store_local later) */
	SF_IGNORE = 4,   /* judged for what it passes up, the verdict dropped */
	SF_THROUGH = 8,  /* SH_HOLD: the memory is written, so link and share */
	SF_GIVEN = 16,   /* SH_HOLD: the locals reached hold v's data */
	SF_OP = 32,      /* SH_ASSIGN: s += t, which stores what it makes */
};

struct sym;

struct store {
	enum store_how how;
	unsigned flags;
	const struct node *at;    /* where a refusal is reported */
	const struct node *site;  /* where a store passed up is recorded */
	const struct node *place; /* the place, or the argument stored through */
	const struct node *value; /* the expression stored, if one */
	int vd, lo;               /* hi of the value, lo of the place */
	uint64_t targets;         /* parameters the place reaches */
	struct vsrc v;            /* where the value's data comes from */
	struct store_site msg;    /* SH_INTO, SH_KEEP: how to say it */
	const char *what;         /* E2010: what can't be done */
	const struct sym *callee; /* SH_KEEP: for the notes, with the parameter */
	int param;
};

/* Where a pointer value may come from: parameters of the function being
 * walked (bit i: parameter i, receiver first), or a local's address. */
struct src {
	uint64_t mask;
	int local;
	const char *name; /* the local whose address is held (&x), if known */
};

/* What a call may do with its arguments: the callee's summary or, through a
 * function value, that of every function of the type that is used as a value. */
struct fsum {
	uint64_t stores;
	uint64_t src[64]; /* per parameter stored through: the parameters whose data (sym->ssrc) */
	uint64_t fresh;   /* parameters data the callee makes is stored through */
	uint64_t writes;
	uint64_t keeps, rets;
	const char *name;
	int value;        /* through a function value: parameter 0 is the value itself (its context) */
};

enum { EX_NONE, EX_RETURN, EX_FAIL, EX_DIE, EX_BREAK };

/* What the walk knows of an expression (aval.c). Ask for fields with the
 * AV_ bits; only those are set. */
struct aval {
	int hi;          /* how deep the value's data may live (vdepth) */
	int lo;          /* how long a place lives (storage_depth) */
	int cd;          /* how deep the G memory behind a C pointer may live, -1: C memory */
	uint64_t pm;     /* parameters whose memory it may reach */
	uint64_t pmw;    /* ... writable memory */
	struct vsrc src; /* where its data comes from */
	struct src ptr;  /* where a pointer value comes from */
	int older;       /* may refer to memory not made for it; asking marks the locals it reads */
};
enum { AV_HI = 1, AV_LO = 2, AV_CD = 4, AV_PM = 8, AV_PMW = 16, AV_SRC = 32, AV_PTR = 64, AV_OLDER = 128 };

/* aval.c; s may be NULL where only lo, pm, pmw or ptr are asked */
void aval(struct esc *s, const struct node *e, unsigned want, struct aval *r);
struct vsrc av_var(const struct node *e);
int made_call(const struct node *e);
int made_var(const struct sym *y);
int backing_depth(const struct esc *s, const struct node *b);
int plain_type(const struct type *t);
int cdepth(const struct esc *s, const struct node *p);
void set_older(struct esc *s, struct sym *y);
void set_oblind(struct esc *s);

/* escape.c */
int muted(int id);
int esc_refs(const struct type *t);
int holds_refs(const struct type *t);
int is_builtin_call(const struct node *e, const char *name);
int vdepth(const struct esc *s, const struct node *e);
uint64_t pbit(int i);
int is_alloc(const struct node *x);
const struct node *call_arg(const struct node *call, int i);
int is_mainfile(const struct node *n);
int ref_depth(const struct esc *s, const struct node *a);
int older_of(struct esc *s, const struct node *e);
void older_into(struct esc *s, const struct node *place, const struct node *v);
void share(struct esc *s, const struct node *place, const struct node *v, int through);
void note_given(struct esc *s, const struct node *a, const struct vsrc *v);
void older_bind(struct esc *s, struct sym *y, const struct node *e);
int elem_depth(const struct esc *s, const struct node *e);
int held_name(const struct node *p, int depth, char *buf, size_t n);
void elem_src(const struct esc *s, const struct node *e, struct vsrc *r);
int list_m(const char *m);
extern const struct vsrc v_made; /* data the function makes, or not known */
void ptr_src(const struct node *e, struct src *r);
int own_depth(const struct esc *s, const struct node *a);
void note_store(struct esc *s, const struct node *place, const struct vsrc *v);
void mark_cpool(struct esc *s, struct sym *y, const struct node *v);
uint64_t pmask(const struct node *e);
void place_name(const struct node *p, char *buf, size_t n);
void vsrc_of(const struct esc *s, const struct node *e, struct vsrc *r);
void mark_writes(struct esc *s, uint64_t bits);
uint64_t pmask_w(const struct node *e);
void local_name(const struct node *e, const struct src *r, char *buf, size_t n);
void mark_stores(struct esc *s, uint64_t targets, const struct vsrc *v, const struct node *at);
int storage_depth(const struct esc *s, const struct node *p);
int is_fresh(const struct sym *y);
struct sym *place_var(const struct node *p);

/* esc_call.c */
void mark_bits(struct esc *s, uint64_t *set, uint64_t bits);
void store_note(const struct sym *y, int i, int fresh);
void esc_call(struct esc *s, struct node *n);
void esc_arg(struct esc *s, const struct node *call, const struct fsum *fs, const struct sym *y,
	     int i, const struct node *a, int depth);

/* esc_store.c */
void do_store(struct esc *s, struct store *t);
void store_local(struct esc *s, struct store *t);
int in_map(const struct node *p);

/* esc_excl.c */
int path_of(const struct node *e, const struct sym **root, char *buf, size_t n);
uint64_t call_muts(const struct node *n, uint64_t *hold);
void excl_call(struct esc *s, const struct node *n);
void excl_change(struct esc *s, const struct node *at, const struct sym *root, const char *p);
void excl_change_expr(struct esc *s, const struct node *at, const struct node *e);
void excl_alias(struct esc *s, struct sym *y, const struct node *e, const char *suffix);

/* esc_grow.c */
int unbounded(const struct node *n);
const struct node *unwrapped(const struct node *e);
void record_alloc(struct esc *s, const struct node *e);
void note_alloc(struct esc *s, const struct node *e);
void push_loop(struct esc *s, const struct node *n, int counts);
int block_exit(const struct node *b);
void block_ends(struct esc *s, int ex, int by);
int fails_allocating(const struct node *e);
void pass_failure(struct esc *s, const struct node *e);
void loop_warn(const struct esc *s, const struct node *n, const struct node *e);

/* esc_sum.c */
int fn_has_type(const struct node *fn, const struct type *ft, int bound);
void fsum_type(const struct type *ft, struct fsum *f);
const struct sym *known_callee(const struct node *call, int *bound);
int is_fn_value_call(const struct node *call);
uint64_t into_bits(const struct node *fn);
uint64_t keep_bits(const struct node *fn, uint64_t *mut);
uint64_t src_bits(const struct node *fn);
void type_mask(const struct type *t, struct fsum *f);
int call_sum(const struct node *call, struct fsum *f);
uint64_t kept_or_returned(const struct sym *y, const struct node *fn);

/* esc_wait.c */
void mark_wait(struct esc *s, const struct node *at, const struct sym *via, const char *what);
void call_waits(struct esc *s, const struct node *n);

/* esc_pure.c */
void mark_effect(struct esc *s, const struct node *at, const struct sym *via, const char *what);
void call_effects(struct esc *s, const struct node *n);

#endif
