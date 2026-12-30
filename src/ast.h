#ifndef AST_H
#define AST_H
#include <stdio.h>
#include "arena.h"
#include "lex.h"

/* Expression kinds must stay last, starting at IDENT (dumper and checker rely on it). */
#define NODES(X) \
	X(ROOT) X(IMPORT) X(INCLUDE) X(LINK) X(SETTING) X(CBLOCK) X(FN) X(CFN) X(CCONST) X(CTYPE) X(CONST) X(PARAM) X(STRUCT) X(ENUM) X(FINIT) \
	X(IFACE) X(TNAME) X(TCNAME) X(TPTR) X(TSLICE) X(TMAP) X(TCHAN) X(TOPT) X(TRES) X(TFN) \
	X(BLOCK) X(LET) X(ASSIGN) X(INCDEC) X(IF) X(FOR) \
	X(RETURN) X(BREAK) X(CONTINUE) X(DEFER) X(POOL) X(GROUP) X(SPAWN) X(MATCH) X(ARM) X(SELECT) \
	X(IDENT) X(INT) X(FLOAT) X(STR) X(INTERP) X(CHAR) X(BOOL) X(NONE) \
	X(UNARY) X(BINARY) X(CALL) X(INDEX) X(SLICE) X(FIELD) X(PROP) X(OR) X(SLIT) X(ALIT) X(FMT) X(MLIT) X(COND) X(WRAP) X(PCAST)

enum node_kind {
#define X(n) N_##n,
	NODES(X)
#undef X
	N__COUNT
};

struct type;
struct sym;

/* Lists are linked through ->next, in source order. Expressions used as
 * statements appear directly in a block's list. */
struct node {
	enum node_kind kind;
	int line, col;
	struct node *next;
	struct type *ty;  /* set by the checker: expressions, LET, FOR var, PARAM, FN (return), STRUCT, FINIT, CCONST */
	struct sym *sym;  /* set by the checker: IDENT, LET, PARAM, FOR, FN/CFN, callee, OR (err), STRUCT, CCONST, CONST, C.NAME */
	int aux;          /* set by the checker: push target arena (0 current, 1+k pool depth k, -1 global) */
	int pub;          /* FN STRUCT ENUM CONST: declared pub (visible to importers) */
	int sel;          /* set by the checker: a select arm's channel operation, its arm's number + 1 */
	int copy;         /* set by the checker: this value is taken out of a map's storage (an entry, or the
	                     end of a path through one: m[k].f, v.f in a loop over m), so it is copied into
	                     the current arena here; the path up to it is read in place */
	int cloned;       /* set by the checker: copy was asked for with .clone(): a value taken out of an
	                     owner is copied here, and `x := ...` is no borrow of its entry */
	int roplace;      /* set by the checker: this place is reached through a const &T (nothing is written
	                     through it; what is read out of it is const too) */
	int retarm;       /* set by the checker: a branch of an if or match expression that is, or is a branch
	                     of, the value of a return: given on as it was given, like the value itself */
	struct type *wty; /* set by the checker: a call's result (or its unwrapping) made read-only
	                     because it may come from a read-only argument: its type as
	                     declared */
	const struct node *rosrc; /* ...and that argument */
	int rescall;      /* set by the checker: a call of a user function, its result as writable as
	                     the arguments its type says it may come from; rrecv: a method's receiver */
	const struct node *rrecv;
	union {
		struct { struct node *items; } root;
		struct { const char *text, *name; } raw; /* INCLUDE CBLOCK INT FLOAT STR CHAR: source text; LINK: library;
		                                            IMPORT: path, and the module's name (NULL: from the path);
		                                            SETTING: #NAME VALUE, the program's (name: stdout,
		                                            stack, maphash; text: the value, a stack size in bytes) */
		struct { const char *name, *mod; struct node *targs; } ident; /* IDENT TNAME TCNAME; TNAME mod.Name: mod;
		                                                                  TNAME Name[T, U], IDENT f[T, U]: targs (type nodes) */
		struct {
			const char *name;
			int nline, ncol;                  /* where the name is (line encoded as a node's; 0: none) */
			struct node *params, *ret, *body; /* ret NULL = void; body NULL for a CFN declaration
			                                     (set: a C function defined in G) */
			struct node *recv;                /* method receiver (a PARAM); NULL for functions */
			struct node *tparams;             /* fn name[T, U: ordered]: PARAMs (type: the constraint's TNAME or NULL) */
			int inst;                         /* set by the checker: an instance of a generic (its C name's number) */
			int generic;                      /* set by the checker: a generic template (not checked or emitted) */
			int spawned;                      /* set by the checker: spawned as a task somewhere */
			int valued;                       /* set by the checker: used as a function value (has a thunk) */
			int bound;                        /* set by the checker: bound by bind(f, x) or a method value */
			int test;                         /* test "name" { }: a test (name: test "name"), a ! function
			                                     run only by gxc -T; 1 + its number in the file */
			                                  /* TFN: params are type nodes, ret the result type */
			int variadic;
			int lit;                          /* a function literal, lifted to the top level by the parser */
			int noalloc;                      /* noalloc fn: allocates nothing in its caller's arena */
			int waits;                        /* waits before a fn C.: it may let other tasks run */
			int blocking;                     /* blocks before a fn C.: it blocks, so a thread of the pool makes the call */
			int nowait;                       /* nowait fn: never lets another task of its thread run */
			int marks;                        /* under the marks (what isn't mut is read-only): every G
			                                     function, TFN and interface method; not a C function's type */
			int wctx;                         /* fn (mut) m() in an interface, fn (mut)(T) R as a type:
			                                     it may write its receiver, or what it is bound to; 2: (into),
			                                     it may also store data it makes there */
			unsigned long long pmut;          /* TFN: bit i, parameter i is mut */
			unsigned long long pinto;         /* TFN: bit i, parameter i is into (and mut) */
			unsigned long long pkeep;         /* TFN: bit i, parameter i is keep */
			const char **outer;               /* lit: names the functions around it declare before it
			                                     (NULL-terminated), for the error when one is used */
		} fn;
		struct { const char *name; struct node *type; int is_mut, is_into, is_keep, scratch; } param; /* PARAM, struct fields,
		                                    CCONST, CTYPE (a TFN); is_mut: a fn's mut parameter; is_into: into (stage D),
		                                    is_mut too; is_keep: keep (stage D: stored or returned) */
		struct { const char *name; struct node *type, *value; } cst; /* CONST: type may be NULL */
		struct {
			const char *name;
			struct node *fields; /* PARAM nodes */
			int c;               /* 0 G struct, 1 struct C.name (C's struct name), 2 type C.name struct (a typedef) */
			struct node *tparams; /* struct Name[T, U]: PARAMs as for fn */
		} struct_;
		struct { const char *name; struct node *variants; } enum_; /* variants: STRUCT nodes (fields may be empty);
		                                                              IFACE: variants are its methods, FN
		                                                              nodes without bodies */
		struct { const char *name; struct node *value; } finit;    /* field: value in a literal */
		struct { const char *name, *variant, *mod; struct node *inits, *targs; } slit; /* Name{}, E.V{}, m.Name{}, m.E.V{}, Name[T]{}
		                                                                        (the parser leaves m.Name as name.variant) */
		struct { struct node *expr, *arms; } match;                /* arms: ARM nodes; SELECT: expr NULL */
		struct { struct node *pats, *body; int is_else; } arm;     /* pats { body } | else { body };
		                                                              in a SELECT: pats is the arm's
		                                                              operation (ch.send(v), ch.recv(), or
		                                                              a LET v := ch.recv()), is_else 1:
		                                                              default { }, 2: after ms { } (pats ms) */
		struct { struct node *type, *elems; int bare, rodata, list; } alit; /* [elems] or []type{elems}; bare: []type alone, before .zero(n);
                                                              list: list[type]{elems}, a new list;
		                                                              rodata (checker): constants nothing writes, static data */
		struct { struct node *type, *keys, *vals; } mlit;          /* map[K]V{k: v, ...}: parallel lists */
		struct { struct node *elem, *key; } type; /* TPTR TSLICE TOPT TRES TCHAN (elem NULL: !void); TMAP */
		struct { struct node *stmts; int nowait; } block; /* nowait: nowait { } */
		struct { const char *name; struct node *value; int is_mut; int name_col; } let; /* name_col: where the name is */
		struct { enum tok_kind op; struct node *lhs, *rhs; } bin;   /* BINARY ASSIGN */
		struct { enum tok_kind op; struct node *operand; int elem; } unary; /* UNARY INCDEC PROP; WRAP: T or none as ?T;
		                                                               elem: &a[i], an element's address (call arguments only);
		                                                               PCAST: a pointer as ->ty (&void either way) */
		struct { struct node *cond, *then, *els, *bind; } if_;     /* els: NULL, BLOCK or IF; COND: expressions;
		                                                              bind: if v := cond { } (a LET, its value NULL):
		                                                              cond an option, v its value in then */
		struct {
			const char *var, *idx;          /* coll: for [idx,] var in coll; lo/hi: for var in lo..hi */
			struct node *cond, *lo, *hi, *coll, *body; /* cond: while; none of them: infinite */
			struct sym *isym;               /* set by the checker: idx's symbol */
			int is_mut, vline, vcol;        /* for [i,] mut x in xs: x names the element in place; x's
			                                   position */
		} for_;
		struct { struct node *value; } return_;                    /* value may be NULL */
		struct { struct node *body; } defer_;                      /* DEFER: a statement or a block; SPAWN: the call */
		struct { struct node *body, *timeout, *grace; } pool_;     /* POOL GROUP: a block; GROUP: taskgroup(timeout,
		                                                              grace) { }, ms (NULL: none) */
		struct { int value; } bool_;
		struct { struct node *callee, *args; } call;
		struct { struct node *base, *index; } index;
		struct { struct node *base, *lo, *hi; } slice;             /* lo/hi may be NULL */
		struct { struct node *base; const char *name; int nline, ncol; struct node *targs; } field;
		                       /* n*: the name's position; m.f[T]: targs (type nodes) */
		struct { struct node *parts; } interp;                     /* STR segments and exprs (or FMT) */
		struct {
			struct node *expr;   /* ${expr:spec} */
			int width, prec;     /* 0 / -1: none */
			char verb, left, zero; /* verb 0: default */
		} fmt;
		struct {
			struct node *expr, *block;
			struct node *value; /* set by the checker: last statement giving the value, or NULL */
			const char *name;   /* or NAME { }: the error's name; NULL: err */
		} or_;
	};
};

struct node *node_new(struct arena *a, enum node_kind k, int line, int col);

/* Source files. A node's line also names its file: line | index << LINE_SHIFT
 * (index 0 is the main file, so single-file programs have plain lines). */
#define LINE_SHIFT 20
#define LINE_MASK ((1 << LINE_SHIFT) - 1)
int src_add(const char *path);      /* registers a file; returns its index */
int src_find(const char *path);     /* its index, or -1 */
int src_count(void);
const char *src_path(int index);
const char *src_name(int line);     /* the file of an encoded line */
int src_line(int line);             /* the line within it */
extern int src_msun; /* a source file carries Sun's msun notice (lib/math.gx): the C must too */
extern int src_whatwg; /* the same for WHATWG's (lib/html_entities.gx) */
void ast_dump(FILE *out, const struct node *root);
struct node *ast_clone(struct arena *a, const struct node *n); /* a deep copy (n->next not followed) */
void ast_each(const struct node *n, void (*f)(void *ctx, const struct node *child, const struct node *parent),
              void *ctx); /* f for each child, with n as parent */
void ast_dump_typed(FILE *out, const struct node *root); /* appends :type to expressions */

#endif
