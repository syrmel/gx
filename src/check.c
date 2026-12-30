#include <setjmp.h>
#include <stdarg.h>
#include <stdio.h>
#include <ctype.h>
#include <stdlib.h>
#include <string.h>
#include "escape.h"
#include "borrow.h"
#include "util.h"
#include "kinds.h"

struct scope {
	struct sym *syms;
	struct scope *parent;
	/* an or block's error, declared only when the block uses it (so an or
	 * inside another needs no name of its own unless both use theirs) */
	struct node *pending;   /* the N_OR, or NULL */
	const char *pname;      /* its name: err, or or NAME { } */
	int ppool;              /* the pool depth at the or */
	int inner_used;         /* an or block inside used the same name */
};

/* Error recovery: an error unwinds to the innermost recovery point (each
 * statement, each top-level declaration), which restores the checker's
 * state and goes on with the next one. Names whose declaration failed get
 * the poison type, and anything using them is dropped without a message,
 * so one mistake gives one error. */
#define MAX_ERRORS 20

struct recover {
	jmp_buf jb;
	struct recover *prev;
	struct scope *scope;
	int mod;
	int loops, allow_wrapped, in_defer, loop_base, pool_depth, groups, group_pool;
};

static struct type ty_bad = { .kind = TY_ERROR, .name = "<error>", .cname = "void" };

/* A module is one source file: its own top-level scope (under the builtins)
 * and its own C declarations. */
struct module {
	struct scope scope;
	struct sym *cfns;
	const char *name; /* for type names: the file's base name */
};

/* a method whose declaration failed: its type has no such method, and a use says nothing more */
struct fmeth {
	const struct node *fn;
	struct fmeth *next;
};

struct checker {
	int join_retry;        /* a fn-typed local was given a value with more marks */
	struct arena *a;
	const char *path;
	struct scope *scope;
	struct module *mods;   /* by source file index */
	int mod;               /* the module being checked */
	struct sym *cfns;      /* the C namespace of that module: declared C functions */
	struct sym *methods;   /* all methods; each finds its struct through decl->fn.recv */
	struct sym *fns;       /* all functions (not methods), via allnext */
	struct type *ret;      /* return type of the function being checked */
	int loops;             /* loop nesting depth */
	int allow_wrapped;     /* the next CALL may yield !T/?T (operand of or / ?) */
	int in_defer;          /* inside a deferred statement: it must not leave */
	const struct node *elem_arg; /* the call argument being checked: it may be &a[i] */
	const struct node *path_base; /* the base of a path being checked (x in x.f, x[i], x.m()): read on, not out */
	const struct node *ro_arg;    /* an argument for a read-only parameter: read whole, but not as a writer */
	const struct node *let_init;  /* an immutable let's value: not a use as a writer itself; its alias carries its uses */
	int loop_base;         /* loop depth where the innermost deferred statement starts */
	int pool_depth;        /* number of enclosing pool blocks */
	int groups;            /* number of enclosing group blocks */
	int group_pool;        /* the pool depth of the innermost group */
	struct node *group;    /* the innermost group block (its ty: ! once it spawns a ! function) */
	struct recover *recover; /* innermost recovery point; NULL: errors are fatal */
	void *esc;               /* the escape walk (struct esc), while reporting */
	int nerr;
	struct fmeth *failed_meths;
	/* generics */
	struct generic *generics;   /* all generic functions and structs */
	struct pending *pending, **pending_tail; /* instance bodies to check */
	struct node **root_tail;    /* where checked instances join the program */
	struct sinst *unordered;    /* struct instances made before the dependency order exists */
	int ordered;                /* the order exists: order new instances at once */
	int inst_depth, ninst;
	int binding;                /* checking bind's function: not a plain function value */
	const struct node *fn;      /* the function being checked */
	const struct node *ret_value; /* the value of the return being checked: error(...) there fails */
};

struct generic;

/* a folded constant (see "constants" below) */
enum ck { CK_INT, CK_BIG, CK_FLOAT, CK_BOOL, CK_STR };

struct cval {
	enum ck k;
	int64_t i;     /* CK_INT */
	double f;      /* CK_FLOAT */
	int b;         /* CK_BOOL */
	const char *s; /* CK_STR: literal source text; CK_BIG: integer literal text */
};

static struct type *check_expr(struct checker *c, struct node *n, struct type *want);
static void mut_use(const struct node *n);
static int param_ref(const struct checker *c, const struct node *n);
static struct type *fn_join(struct checker *c, const struct type *a, const struct type *b);
static struct type *join_of(const struct node *let);
static void join_add(const struct node *let, struct type *t);
static int writes_ctx(const struct type *ft);
static int into_ctx(const struct type *ft);
static unsigned long long keep_rel(struct type **ps, int n);
static struct type *fn_marked(struct checker *c, struct type **ps, int n, struct type *ret, unsigned long long pmut,
                              unsigned long long pinto, unsigned long long pkeep, int wctx);
static void addr_use(const struct node *n);
static void marks_note(struct checker *c, const struct node *n);
static void decl_note(struct checker *c, struct sym *y);
static void fnmark_note(const struct node *at, const struct type *t, const struct type *want);
static void grow_note(struct checker *c, const struct node *base, struct type *t);
static int is_list_t(const struct type *t);
static int list_place(const struct node *b);
static struct type *check_elem_addr(struct checker *c, struct node *n, struct node *x);
static struct type *inst_struct(struct checker *c, struct generic *g, struct type **args, const struct node *at);
static struct type *check_generic_call(struct checker *c, struct node *n, struct sym *y);
static struct sym *generic_value(struct checker *c, struct node *at, struct sym *y, struct node *targs);
static void fold(struct checker *c, const struct node *e, struct cval *v);
static void check_stmt(struct checker *c, struct node *n);
static void check_leaving(struct checker *c, struct node *n);
static struct type *check_group(struct checker *c, struct node *n);
static struct type *resolve_value_type(struct checker *c, const struct node *n);
static void check_assignable(struct checker *c, const struct node *lhs, const struct node *at, int map_ok);
static const struct type *ro_path(const struct node *p);
static void check_arg(struct checker *c, struct node *arg, struct type *param, const char *prefix, const char *fname);
static struct type *check_builtin(struct checker *c, struct node *n, struct sym *y);
static struct type *check_str_method(struct checker *c, struct node *n);
static struct type *check_map_method(struct checker *c, struct node *n, struct type *t);
static struct type *check_chan_method(struct checker *c, struct node *n, struct type *t);
static struct type *check_dec_method(struct checker *c, struct node *n);
static int sendable(const struct type *t);
static struct type *check_optconv(struct checker *c, struct node *n);
static struct node *copy_lit(struct checker *c, const struct node *t);
static struct node *path_copy(struct checker *c, const struct node *t, int line, int col);

int check_lenient;
/* every let checked under the marks, with its function: for the warning that a mut isn't needed */
static struct node **let_list;
static const struct node **let_fn;
static int nlets, caplets;

int check_lets(struct node ***lets, const struct node ***fns)
{
	*lets = let_list;
	*fns = let_fn;
	return nlets;
}
int check_quiet;
static int check_nerr;

int check_errors(void)
{
	return check_nerr;
}

static int uses_tasks;

int check_uses_tasks(void)
{
	return uses_tasks;
}

static _Noreturn void unwind(struct checker *c)
{
	if (!c->recover)
		exit(1);
	longjmp(c->recover->jb, 1);
}

/* Notes for the next error: where to look to understand it (where a callee
 * stores what the error is about, and through which calls). That error prints
 * them and clears them. */
/* Diagnostics go to stderr, or, while a function is checked a first time
 * that may be checked again (item 6), to a buffer: replayed if it stands,
 * dropped if not. */
static FILE *diag_buf;

static FILE *diag_out(void)
{
	return diag_buf ? diag_buf : stderr;
}

static void diag_flush(void)
{
	int ch;

	if (!diag_buf)
		return;
	fflush(diag_buf);
	rewind(diag_buf);
	while ((ch = getc(diag_buf)) != EOF)
		putc(ch, stderr);
	fclose(diag_buf);
	diag_buf = NULL;
}

/* after a type's name in a diagnostic: " (read-only)" unless the name says it */
static const char *rosfx(const struct type *t)
{
	return strncmp(t->name, "read-only ", 10) == 0 ? "" : " (read-only)";
}

enum { MAX_NOTES = 4 };
static const struct node *note_at[MAX_NOTES];
static char note_msg[MAX_NOTES][256];
static int nnotes;

void cnote(const struct node *at, const char *fmt, ...)
{
	va_list ap;

	if (nnotes == MAX_NOTES)
		return;
	va_start(ap, fmt);
	vsnprintf(note_msg[nnotes], sizeof note_msg[nnotes], fmt, ap);
	va_end(ap);
	note_at[nnotes++] = at;
}

int esc_rule;

/* Under the marks, the sentence each escape rule falls under
 * (tests/marks/rules), for its error: 2 homes, 3 borrows, 4 exclusivity */
static const char *sentence_of(int rule)
{
	static const char *s2 = " (sentence 2: nothing points at a home that dies sooner)",
	                  *s3 = " (sentence 3: borrows don't outlive the call or scope that made them)",
	                  *s4 = " (sentence 4: while you change something, nothing else touches it)";

	switch (rule) {
	case 5: case 12: case 14: case 19: case 21:
		return s3;
	case 10: case 16:
		return s4;
	default:
		return rule > 0 && rule <= 21 ? s2 : "";
	}
}

static int nargs_of(const struct node *call)
{
	const struct node *a;
	int k = 0;

	for (a = call->call.args; a; a = a->next)
		k++;
	return k;
}

/* The errors printed so far: the same one again (a generic's instances each
 * check the same source) is counted but not printed twice. */
static char **seen_err;
static int nseen_err;

static int seen_before(const char *line)
{
	int i;

	for (i = 0; i < nseen_err; i++)
		if (strcmp(seen_err[i], line) == 0)
			return 1;
	if (nseen_err < MAX_ERRORS) {
		seen_err = xrealloc(seen_err, (size_t)(nseen_err + 1) * sizeof *seen_err);
		seen_err[nseen_err] = xrealloc(NULL, strlen(line) + 1);
		strcpy(seen_err[nseen_err++], line);
	}
	return 0;
}

/* an error's text, its notes and the count: cerr and cerr_go */
static void verr(struct checker *c, const struct node *at, const char *code, const char *fmt, va_list ap)
{
	char msg[512], line[768];
	const char *sentence = "";
	int i, dup = 0;

	vsnprintf(msg, sizeof msg, fmt, ap);
	if (esc_rule && !strstr(msg, "(sentence") && !mkmuted("sentence"))
		sentence = sentence_of(esc_rule);
	esc_rule = 0;
	fflush(stdout);
	snprintf(line, sizeof line, "%s:%d:%d: error: %s%s [%s]\n", src_name(at->line), src_line(at->line), at->col, msg,
	         sentence, code);
	if (!check_quiet)
		dup = seen_before(line);
	if (!check_quiet && !dup)
		fputs(line, diag_out());
	for (i = 0; i < nnotes && !check_quiet && !dup; i++)
		fprintf(diag_out(), "%s:%d:%d: note: %s\n", src_name(note_at[i]->line), src_line(note_at[i]->line),
		        note_at[i]->col, note_msg[i]);
	nnotes = 0;
	if (++c->nerr >= MAX_ERRORS && !check_quiet && !dup) {
		diag_flush();
		fprintf(stderr, "%s: too many errors, stopping\n", c->path);
		exit(1);
	}
}

_Noreturn void cerr(struct checker *c, const struct node *at, const char *code, const char *fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	verr(c, at, code, fmt, ap);
	va_end(ap);
	unwind(c);
}

/* An escape error (src/escape.c, ecerr): reported, and the walk of the
 * function goes on, so every store that outlives its pool is named in one
 * run, not one per run. One error a line (a second rule refusing the same
 * statement adds nothing), and after GO_MAX in one function the rest is
 * left for the next run. cerr_go_fn starts a function. */
enum { GO_MAX = 10 };
static int go_line[GO_MAX], go_n;

void cerr_go_fn(void)
{
	go_n = 0;
}

void cerr_go(struct checker *c, const struct node *at, const char *code, const char *fmt, ...)
{
	va_list ap;
	int i;

	for (i = 0; i < go_n; i++)
		if (go_line[i] == at->line) {
			esc_rule = 0;
			nnotes = 0;
			return;
		}
	go_line[go_n++] = at->line;
	va_start(ap, fmt);
	verr(c, at, code, fmt, ap);
	va_end(ap);
	if (go_n == GO_MAX)
		unwind(c);
}

/* A warning: reported, but the program still compiles. */
void cwarn(const struct node *at, const char *code, const char *fmt, ...)
{
	char msg[512];
	va_list ap;

	if (check_quiet)
		return;
	va_start(ap, fmt);
	vsnprintf(msg, sizeof msg, fmt, ap);
	va_end(ap);
	fflush(stdout);
	fprintf(diag_out(), "%s:%d:%d: warning: %s [%s]\n", src_name(at->line), src_line(at->line), at->col, msg, code);
}

/* A warning that a mark isn't needed (mut, into, keep): held, and printed
 * only if the program has no errors. Its premise is that the code around it
 * is right; next to an error it would advise the opposite of the fix (a
 * caller's mut "isn't needed" because the callee forgot its own). */
static char **held;
static int nheld;

void cwarn_unneeded(const struct node *at, const char *code, const char *fmt, ...)
{
	char msg[256], line[512];
	va_list ap;
	size_t n;

	if (check_quiet)
		return;
	va_start(ap, fmt);
	vsnprintf(msg, sizeof msg, fmt, ap);
	va_end(ap);
	n = (size_t)snprintf(line, sizeof line, "%s:%d:%d: warning: %s [%s]\n", src_name(at->line),
	                     src_line(at->line), at->col, msg, code) + 1;
	if (n > sizeof line)
		n = sizeof line;
	held = xrealloc(held, (size_t)(nheld + 1) * sizeof *held);
	held[nheld] = xrealloc(NULL, n);
	memcpy(held[nheld++], line, n);
}

/* Print the held warnings if print, then drop them. */
static void held_flush(int print)
{
	int i;

	fflush(stdout);
	for (i = 0; i < nheld; i++) {
		if (print)
			fputs(held[i], stderr);
		free(held[i]);
	}
	nheld = 0;
}

/* Plain int written in a C declaration: G's int is 64-bit, C's 32. */
static void c_int_warn(const struct node *t)
{
	const struct node *p;

	if (!t)
		return;
	switch (t->kind) {
	case N_TNAME:
		if (!t->ident.mod && !t->ident.targs && strcmp(t->ident.name, "int") == 0)
			cwarn(t, W1001, "int is 64-bit in G; C's int is 32: write i32 (or i64 for a long)");
		return;
	case N_TPTR:
	case N_TOPT:
		c_int_warn(t->type.elem);
		return;
	case N_TFN:
		for (p = t->fn.params; p; p = p->next)
			c_int_warn(p);
		c_int_warn(t->fn.ret);
		return;
	default:
		return;
	}
}

/* Uses a name whose declaration already failed: drop it quietly. */
static void check_poison(struct checker *c, const struct sym *y)
{
	if (y && y->type == &ty_bad)
		unwind(c);
}

static void rec_enter(struct checker *c, struct recover *r)
{
	r->prev = c->recover;
	r->scope = c->scope;
	r->mod = c->mod;
	r->loops = c->loops;
	r->allow_wrapped = c->allow_wrapped;
	r->in_defer = c->in_defer;
	r->loop_base = c->loop_base;
	r->pool_depth = c->pool_depth;
	r->groups = c->groups;
	r->group_pool = c->group_pool;
	c->recover = r;
}

/* After an unwind: back to the state at rec_enter (still installed). */
static void rec_restore(struct checker *c, struct recover *r)
{
	if (c->mod != r->mod) { /* an error while instantiating another module's generic */
		c->mods[c->mod].cfns = c->cfns;
		c->mod = r->mod;
		c->cfns = c->mods[r->mod].cfns;
	}
	c->scope = r->scope;
	c->loops = r->loops;
	c->allow_wrapped = r->allow_wrapped;
	c->in_defer = r->in_defer;
	c->loop_base = r->loop_base;
	c->pool_depth = r->pool_depth;
	c->groups = r->groups;
	c->group_pool = r->group_pool;
}

static void rec_leave(struct checker *c, struct recover *r)
{
	c->recover = r->prev;
}

/* Runs f(c, n) under a recovery point; 1 if it failed (and was recovered).
 * Volatile, so nothing the caller relies on lives in a register across setjmp. */
static int attempt(struct checker *volatile c, void (*volatile f)(struct checker *, struct node *),
                   struct node *volatile n)
{
	struct recover r;

	rec_enter(c, &r);
	if (setjmp(r.jb) == 0) {
		f(c, n);
		rec_leave(c, &r);
		return 0;
	}
	rec_restore(c, &r);
	rec_leave(c, &r);
	return 1;
}

static struct sym *lookup(struct checker *c, const char *name);

/* A declaration of name failed: declare it as poison, unless it exists. */
static void poison(struct checker *c, const char *name, enum sym_kind k)
{
	struct sym *y;

	if (!name || lookup(c, name))
		return;
	y = ARENA_NEW(c->a, struct sym);
	y->kind = k;
	y->name = name;
	y->type = &ty_bad;
	y->next = c->scope->syms;
	c->scope->syms = y;
}

/* "line:col" of n, with its file first if that isn't at's file */
static const char *where(struct checker *c, const struct node *at, const struct node *n)
{
	char buf[512];
	int k;

	if (at->line >> LINE_SHIFT == n->line >> LINE_SHIFT)
		k = snprintf(buf, sizeof buf, "%d:%d", src_line(n->line), n->col);
	else
		k = snprintf(buf, sizeof buf, "%s:%d:%d", src_name(n->line), src_line(n->line), n->col);
	return arena_strndup(c->a, buf, (size_t)(k < (int)sizeof buf ? k : (int)sizeof buf - 1));
}

/* ---- scopes ---- */

/* Makes the module of node n current (its scope and C declarations). */
static void enter(struct checker *c, const struct node *n)
{
	int m = n->line >> LINE_SHIFT;

	c->mods[c->mod].cfns = c->cfns;
	c->mod = m;
	c->cfns = c->mods[m].cfns;
	c->scope = &c->mods[m].scope;
}

/* name in module m's own top level (not the builtins), or NULL */
static struct sym *lookup_in(struct checker *c, int m, const char *name)
{
	struct sym *y;

	for (y = c->mods[m].scope.syms; y; y = y->next)
		if (strcmp(y->name, name) == 0)
			return y;
	return NULL;
}

static struct sym *lookup(struct checker *c, const char *name);
_Noreturn void cerr(struct checker *c, const struct node *at, const char *code, const char *fmt, ...);

/* y, found in module m, is used from the module being checked: it must be
 * pub there (C declarations, which live elsewhere, are always visible). */
static void check_pub(struct checker *c, const struct node *at, const struct sym *m, const struct sym *y)
{
	const struct node *d = y->decl;

	if (!d || (d->kind != N_FN && d->kind != N_STRUCT && d->kind != N_ENUM && d->kind != N_CONST &&
	           d->kind != N_IFACE))
		return;
	if (d->pub || d->line >> LINE_SHIFT == c->mod)
		return;
	cerr(c, at, E1001, "%s.%s is private to module %s; declare it pub %s there", m->name, y->name, m->name,
	     d->kind == N_FN ? "fn" : d->kind == N_STRUCT ? "struct" : d->kind == N_ENUM ? "enum" :
	     d->kind == N_IFACE ? "interface" : "const");
}

/* mod.name where mod names an imported module: the symbol (an error if the
 * module has no such name); NULL if n is something else. */
static struct sym *qualified(struct checker *c, struct node *n)
{
	struct sym *m, *y;

	if (n->kind != N_FIELD || n->field.base->kind != N_IDENT)
		return NULL;
	m = lookup(c, n->field.base->ident.name);
	if (!m || m->kind != SYM_MODULE)
		return NULL;
	n->field.base->sym = m;
	y = lookup_in(c, m->mod, n->field.name);
	if (!y)
		cerr(c, n, E1002, "module %s has no '%s'", m->name, n->field.name);
	check_pub(c, n, m, y);
	return y;
}

static struct sym *module_sym(struct checker *c, const struct node *at, const char *name)
{
	struct sym *m = lookup(c, name);

	if (!m || m->kind != SYM_MODULE)
		cerr(c, at, E1003, "%s is not an imported module", name);
	return m;
}

static void push(struct checker *c, struct scope *s)
{
	s->syms = NULL;
	s->pending = NULL;
	s->pname = NULL;
	s->inner_used = 0;
	s->parent = c->scope;
	c->scope = s;
}

static void pop(struct checker *c)
{
	c->scope = c->scope->parent;
}

_Noreturn void cerr(struct checker *c, const struct node *at, const char *code, const char *fmt, ...);

/* The pending error of the or block whose scope is s, declared now that
 * something in the block uses it. */
static struct sym *materialize(struct checker *c, struct scope *s)
{
	struct node *n = s->pending;
	struct scope *t;
	struct sym *y;

	s->pending = NULL; /* once */
	for (t = s->parent; t; t = t->parent) {
		for (y = t->syms; y; y = y->next)
			if (strcmp(y->name, s->pname) == 0) {
				if (y->decl && y->decl->kind == N_OR)
					cerr(c, n, E1004, "this or block and one around it both use '%s': name one of them (or e { ... })",
					     s->pname);
				cerr(c, n, E1005, "'%s' is already declared: name this error (or e { ... })", s->pname);
			}
		if (t->pending && strcmp(t->pname, s->pname) == 0)
			t->inner_used = 1;
	}
	if (s->inner_used)
		cerr(c, n, E1006, "this or block and one inside it both use '%s': name one of them (or e { ... })", s->pname);
	y = ARENA_NEW(c->a, struct sym);
	y->kind = SYM_VAR;
	y->name = s->pname;
	y->type = type_error_value(c->a); /* err.kind, err.code, err.msg */
	y->decl = n;
	y->pool = s->ppool;
	y->next = s->syms;
	s->syms = y;
	n->sym = y;
	return y;
}

static struct sym *lookup(struct checker *c, const char *name)
{
	struct scope *s;
	struct sym *y;

	for (s = c->scope; s; s = s->parent) {
		for (y = s->syms; y; y = y->next)
			if (strcmp(y->name, name) == 0)
				return y;
		if (s->pending && strcmp(s->pname, name) == 0)
			return materialize(c, s);
	}
	return NULL;
}

static const char *sfmt(struct checker *c, const char *fmt, ...)
{
	char buf[512];
	va_list ap;
	int k;

	va_start(ap, fmt);
	k = vsnprintf(buf, sizeof buf, fmt, ap);
	va_end(ap);
	return arena_strndup(c->a, buf, (size_t)(k < (int)sizeof buf ? k : (int)sizeof buf - 1));
}

/* " (did you mean 'x'?)" for a name nobody declared: the nearest name in
 * scope (builtins and types are in the outermost scope), or "" */
static const char *near_name(struct checker *c, const char *name)
{
	const struct scope *s;
	const struct sym *y;
	const char **cand;
	size_t n = 0, i = 0;
	const char *r;

	for (s = c->scope; s; s = s->parent)
		for (y = s->syms; y; y = y->next)
			n++;
	cand = arena_alloc(c->a, (n + 1) * sizeof *cand);
	for (s = c->scope; s; s = s->parent)
		for (y = s->syms; y; y = y->next)
			if (y->name && ((y->name[0] >= 'a' && y->name[0] <= 'z') || (y->name[0] >= 'A' && y->name[0] <= 'Z') ||
			                y->name[0] == '_'))
				cand[i++] = y->name;
	r = nearest(name, cand, i);
	return r ? sfmt(c, " (did you mean '%s'?)", r) : "";
}

/* the nearest of the n candidates to name, as "did you mean 'x'? " before a
 * message's list, or "" */
static const char *near_of(struct checker *c, const char *name, const char *const *cand, size_t n)
{
	const char *r = nearest(name, cand, n);

	return r ? sfmt(c, "did you mean '%s'? ", r) : "";
}

/* No shadowing: a name may not repeat anywhere in the scope chain. */
static struct sym *declare(struct checker *c, const struct node *at, enum sym_kind k,
                           const char *name, struct type *t, struct node *decl)
{
	struct sym *prev, *y;

	if (strcmp(name, "C") == 0)
		cerr(c, at, E1007, "'C' is reserved");
	prev = lookup(c, name);
	check_poison(c, prev); /* its first declaration failed and said why */
	if (prev) {
		if (!prev->decl)
			cerr(c, at, E1008, "'%s' is a %s and cannot be redeclared", name,
			     prev->kind == SYM_TYPE ? "type name" : "builtin function");
		for (y = c->scope->syms; y && y != prev; y = y->next)
			;
		if (!y) /* in an outer scope: say what it would hide */
			cerr(c, at, E1009, "'%s' would hide the %s declared at %s (no shadowing in G: rename one)", name,
			     prev->kind == SYM_FN ? "function" : prev->kind == SYM_TYPE ? "type" :
			     prev->kind == SYM_CONST ? "constant" : prev->kind == SYM_MODULE ? "module" :
			     prev->decl->kind == N_PARAM ? "parameter" : "variable",
			     where(c, at, prev->decl));
		cerr(c, at, E1010, "'%s' redeclared (previous declaration at %s)", name, where(c, at, prev->decl));
	}
	y = ARENA_NEW(c->a, struct sym);
	y->kind = k;
	y->name = name;
	y->type = t;
	y->decl = decl;
	y->group = c->groups;
	y->next = c->scope->syms;
	c->scope->syms = y;
	return y;
}

static struct sym *find_in(struct sym *list, const char *name)
{
	for (; list; list = list->next)
		if (strcmp(list->name, name) == 0)
			return list;
	return NULL;
}

/* C.name: declared in this module, or in a module it imports (C has one
 * namespace, and a module of bindings is meant to be imported). */
static struct sym *find_cfn(struct checker *c, const char *name)
{
	struct sym *y = find_in(c->cfns, name), *m;

	for (m = c->mods[c->mod].scope.syms; m && !y; m = m->next)
		if (m->kind == SYM_MODULE && m->mod != c->mod)
			y = find_in(c->mods[m->mod].cfns, name);
	return y;
}

/* ---- small predicates ---- */

static int is_int(const struct type *t) { return t->kind == TY_INT; }
/* Constraints of type parameters (fixed: no user-defined ones). number
 * implies ordered implies comparable; key implies comparable. */
enum constraint { CON_NONE, CON_COMPARABLE, CON_ORDERED, CON_NUMBER, CON_KEY };
static const char *const con_names[] = { "any type", "comparable", "ordered", "number", "key" };

static int is_num(const struct type *t)
{
	return t->kind == TY_INT || t->kind == TY_FLOAT || t->kind == TY_DEC ||
	       (t->kind == TY_PARAM && t->constraint == CON_NUMBER);
}

static int is_ordered(const struct type *t)
{
	return is_num(t) || t == &ty_string || (t->kind == TY_PARAM && t->constraint == CON_ORDERED);
}
int is_ptropt(const struct type *t) { return t->kind == TY_OPTION && t->elem->kind == TY_PTR; }
/* !T and ?T other than ?&T: a struct with ok (and val, err) in C. */
static int is_wrapped(const struct type *t) { return t->kind == TY_RESULT || (t->kind == TY_OPTION && !is_ptropt(t)); }
/* A call's !T holds what its T holds: every classification of what a value
 * refers to looks at the T. (A result is only ever a function's: no field,
 * element, key or parameter has one, so is_owned, has_slab and has_list
 * never meet it.) Without this a !string was classed as holding nothing,
 * and what a call made behind a ! was taken for static data (hole 7). */
const struct type *res_value(const struct type *t)
{
	return t->kind == TY_RESULT && t->elem && !mkmuted("resregion") ? t->elem : t;
}
/* ?T other than ?&T, as a value (milestone 16b) */
int is_valopt(const struct type *t) { return t->kind == TY_OPTION && !is_ptropt(t); }
/* &void and ?&void: C's void * (milestone 17b) */
int is_voidp(const struct type *t) { return t->kind == TY_PTR && t->elem == &ty_void; }
static int is_voidopt(const struct type *t) { return is_ptropt(t) && is_voidp(t->elem); }

static int iface_fits(const struct type *t, const struct type *iface, const char **why);
static int iface_byval(const struct type *t, const struct type *it, const char **why);
static int iface_ro(const struct type *t, const struct type *it, const char **why);
static void iface_hint(struct checker *c, const struct node *at, const struct type *t, const struct type *want);
static struct type *module_type(struct checker *c, const char *name);

/* t can be used where want is expected: the same type, T / none into ?T,
 * any pointer into &void (a nullable one into ?&void), none as a C
 * callback type (G never calls those, so NULL is harmless), or a &T into
 * an interface T has the methods of (or into ?I). */
/* GXC_MUTATE_MARKS=name (tests/marksmut.sh, TESTING 9): the marks' rule
 * or mechanism name is switched off (all: every one; a,b: both); something
 * must notice */
int mkmuted(const char *name)
{
	static const char *v;
	static int read;

	if (!read) {
		v = getenv("GXC_MUTATE_MARKS");
		read = 1;
	}
	if (!v)
		return 0;
	if (strcmp(v, "all") == 0)
		return 1;
	{ /* a comma-separated list of names */
		size_t k = strlen(name);
		const char *p;

		for (p = v; (p = strstr(p, name)); p += k)
			if ((p == v || p[-1] == ',') && (p[k] == 0 || p[k] == ','))
				return 1;
	}
	return 0;
}

/* fn type t where want is asked: the same parameters and result, and t
 * writes and stores what it makes only where want allows (a reader stands
 * in for a writer, a writer for one that stores; unmarked, everything) */
static int fn_fits(const struct type *t, const struct type *want)
{
	const struct type *tb = t->marked || t->nowait ? t->mbase : t, *wb = want->marked || want->nowait ? want->mbase : want;
	unsigned long long rel = t->marked ? t->prel : want->marked ? want->prel : ~0ull;
	unsigned long long tp = t->marked ? t->pmut : rel, wp = want->marked ? want->pmut : rel;
	unsigned long long ti = t->marked ? t->pinto : rel, wi = want->marked ? want->pinto : rel;
	unsigned long long krel = keep_rel(tb->params, tb->nparams);
	unsigned long long tk = t->marked ? t->pkeep : krel, wk = want->marked ? want->pkeep : krel;

	if (tb != wb || mkmuted("fnfit"))
		return tb == wb;
	if (want->nowait && !t->nowait && !mkmuted("nowaitfit")) /* a function that may wait isn't a nowait one */
		return 0;
	if (!mkmuted("keepfit") && (tk & ~wk & krel))
		return 0;
	if (!mkmuted("intofit") && ((ti & ~wi & rel) || (into_ctx(t) && !into_ctx(want))))
		return 0;
	return !(tp & ~wp & rel) && (!writes_ctx(t) || writes_ctx(want));
}

static int fits(const struct type *t, const struct type *want)
{
	if (t != want && t->kind == TY_FN && want->kind == TY_FN && fn_fits(t, want))
		return 1;
	if (t->kind == TY_FN && want->kind == TY_OPTION && want->elem->kind == TY_FN && t != want->elem &&
	    fn_fits(t, want->elem))
		return 1;
	if (t->kind == TY_PTR && t->list && want->kind == TY_SLICE) /* a list as a view of its elements */
		return t->elem == want || (want->ro && !strcmp(t->elem->cname, want->cname));
	if (t->kind == TY_PTR && t->ro && (want->kind == TY_IFACE || (want->kind == TY_OPTION && want->elem->kind == TY_IFACE)))
		return iface_ro(t->elem, want->kind == TY_IFACE ? want : want->elem, NULL);
	if (t->kind == TY_PTR && want->kind == TY_IFACE)
		return iface_fits(t->elem, want, NULL);
	if (t->kind == TY_PTR && want->kind == TY_OPTION && want->elem->kind == TY_IFACE)
		return iface_fits(t->elem, want->elem, NULL);
	if ((is_voidp(want) || is_voidopt(want)) && (t->kind == TY_PTR || (is_voidopt(want) && is_ptropt(t)))) {
		const struct type *w = is_voidp(want) ? want : want->elem, *f = t->kind == TY_PTR ? t : t->elem;

		return !f->ro || w->ro; /* any pointer becomes &void; a read-only one only a read-only &void */
	}
	if (want->kind == TY_PTR && want->ro && t->kind == TY_PTR) /* &T into const &T: the same pointer */
		return t->elem == want->elem;
	if (is_ptropt(want) && want->elem->ro && (t->kind == TY_PTR || is_ptropt(t))) /* into ?const &T */
		return (t->kind == TY_PTR ? t->elem : t->elem->elem) == want->elem->elem;
	if ((t->kind == TY_STRUCT || t->kind == TY_ENUM) && want->kind == TY_IFACE)
		return iface_byval(t, want, NULL);
	if ((t->kind == TY_STRUCT || t->kind == TY_ENUM) && want->kind == TY_OPTION && want->elem->kind == TY_IFACE)
		return iface_byval(t, want->elem, NULL);
	return t == want ||
	       (want->kind == TY_SLICE && want->ro && t->kind == TY_SLICE && !strcmp(t->cname, want->cname)) || (want->kind == TY_OPTION && (t == want->elem || t == &ty_none)) ||
	       (is_voidp(want) && t->kind == TY_PTR) || (is_voidopt(want) && (t->kind == TY_PTR || is_ptropt(t))) ||
	       (want->kind == TY_CNAME && want->sig && t == &ty_none); /* a NULL C callback */
}

static struct node *wrap_node(struct checker *c, struct node *n, enum node_kind k, struct type *t)
{
	struct node *inner = ARENA_NEW(c->a, struct node);

	*inner = *n;
	inner->next = NULL;
	n->kind = k;
	n->unary.operand = inner;
	n->ty = t;
	return n;
}

/* After fits(n->ty, want): a T or none becoming a ?T value gets an explicit
 * WRAP node (?&T needs none: a pointer is its own option). */
static void iface_use(struct checker *c, struct type *t, struct type *iface, int byval);

static void coerce(struct checker *c, struct node *n, struct type *want)
{
	if (n->ty == want)
		return;
	if (n->ty->kind == TY_PTR && n->ty->list && want->kind == TY_SLICE) { /* l as a []T: *l */
		int ro = n->ty->ro;

		wrap_node(c, n, N_UNARY, n->ty->elem);
		n->unary.op = T_STAR;
		n->unary.elem = 0; /* (the union held the wrapped node's fields) */
		n->roplace = ro;
		n->sym = NULL;
		n->wty = NULL;
		n->rosrc = n->rrecv = NULL;
		n->rescall = n->copy = 0;
		return;
	}
	if ((n->ty->kind == TY_PTR || n->ty->kind == TY_STRUCT || n->ty->kind == TY_ENUM) &&
	    (want->kind == TY_IFACE || (want->kind == TY_OPTION && want->elem->kind == TY_IFACE))) {
		struct type *i = want->kind == TY_IFACE ? want : want->elem;

		if (n->ty->kind == TY_PTR && !n->ty->ro && c->fn && !iface_ro(n->ty->elem, i, NULL) &&
		    !mkmuted("ifaceuse")) {
			/* its methods write what it points to: a writer of it, as a mut parameter was */
			if (n->kind == N_UNARY && n->unary.op == T_AMP)
				addr_use(n->unary.operand);
			else
				mut_use(n);
		}
		if (n->ty->kind == TY_PTR)
			iface_use(c, n->ty->elem, i, 0); /* &T as I: T's table */
		else
			iface_use(c, n->ty, i, 1); /* a small T, copied into the value */
		wrap_node(c, n, N_PCAST, i);
		if (i != want)
			wrap_node(c, n, N_WRAP, want);
		return;
	}
	if ((is_voidp(want) || is_voidopt(want)) && n->ty != &ty_none) { /* a pointer becomes &void */
		wrap_node(c, n, N_PCAST, want);
		return;
	}
	if (is_valopt(want))
		wrap_node(c, n, N_WRAP, want);
}

static int is_lit(const struct node *n)
{
	return n->kind == N_INT || n->kind == N_FLOAT || n->kind == N_CHAR ||
	       (n->kind == N_UNARY && n->unary.op == T_MINUS && is_lit(n->unary.operand));
}

static int is_c_ref(const struct node *n)
{
	return n->kind == N_IDENT && strcmp(n->ident.name, "C") == 0;
}

/* An arm of an if or match expression that leaves instead of giving a
 * value: return, break, continue, or a call of panic or exit (builtins,
 * which can't be redeclared, so the names decide). Its type is "never":
 * it fits any type and is left out when the arms' types are unified. */
int leaves(const struct node *n)
{
	const struct node *f;

	if (!n)
		return 0;
	if (n->kind == N_RETURN || n->kind == N_BREAK || n->kind == N_CONTINUE)
		return 1;
	f = n->kind == N_CALL ? n->call.callee : NULL;
	return f && f->kind == N_IDENT && !f->ident.mod &&
	       (strcmp(f->ident.name, "panic") == 0 || strcmp(f->ident.name, "exit") == 0);
}

static int is_panic(const struct node *n)
{
	const struct sym *y;

	if (n->kind != N_CALL)
		return 0;
	y = n->call.callee->sym;
	return y && y->kind == SYM_BUILTIN && (strcmp(y->name, "panic") == 0 || strcmp(y->name, "exit") == 0);
}

static struct type *char_ptr(struct checker *c)
{
	return type_ptr(c->a, type_cname(c->a, "char"));
}

static int uses_decimal; /* the program uses decimal: the emitter adds its runtime */

static struct type *set(struct node *n, struct type *t)
{
	if (t == &ty_decimal)
		uses_decimal = 1;
	n->ty = t;
	return t;
}

int check_uses_decimal(void)
{
	return uses_decimal;
}

static int uses_blocking; /* a blocks function is called: the emitter adds the pool (runtime/blocking.c) */

void check_note_blocking(void)
{
	uses_blocking = 1;
	uses_tasks = 1;
}

int check_uses_blocking(void)
{
	return uses_blocking;
}

static int uses_flush; /* flush() is called: the emitter adds gxr_flush_r */

int check_uses_flush(void)
{
	return uses_flush;
}

static int uses_threads;
static struct type *par_types[256];
static int npar_types;

int check_uses_threads(void)
{
	return uses_threads;
}

struct type **check_parallel_types(int *n)
{
	*n = npar_types;
	return par_types;
}

/* ---- types ---- */

static struct type *resolve_ret_type(struct checker *c, const struct node *n);

static int generic_arity(const struct generic *g);
static _Noreturn void outer_type(struct checker *c, const struct node *at, const char *name);

/* slab[T], with the types its machinery uses */
static struct type *slab_type(struct checker *c, struct type *v)
{
	type_option(c->a, v); /* get() */
	return type_slab(c->a, v);
}

/* Does t hold a slab (which lift can't copy: its handles name its slots)? */
static int has_slab(const struct type *t)
{
	return tholds(t, TH_SLAB);
}

/* Does t hold a list by value (not behind a pointer)? */
static int has_list(const struct type *t)
{
	return tholds(t, TH_LIST);
}

/* an owner's value (map, cell, slab) holding a list: not yet */
static void owner_list(struct checker *c, const struct node *at, const char *owner, const struct type *v)
{
	if (has_list(v))
		cerr(c, at, E1011, "a %s can't hold a list yet (%s); hold a []T, or a &T to what holds the list", owner, v->name);
}

/* cell[T], with the types its map machinery uses */
static struct type *cell_type(struct checker *c, struct type *v)
{
	type_slice(c->a, &ty_bool); /* keys() */
	type_option(c->a, v);       /* get() */
	return type_cell(c->a, v);
}

/* What a constant table may hold: static data, shared by every thread,
 * nothing that could be written through once read out (deep): numbers,
 * bools, strings, enums and structs of those, and slices of them. (A
 * const []T may hold anything: its elements are const places.) */
static void ro_elem_ok(struct checker *c, const struct node *at, const struct type *t)
{
	const struct field *f;

	switch (t->kind) {
	case TY_INT: case TY_FLOAT: case TY_BOOL: case TY_STRING: case TY_DEC: case TY_PARAM: case TY_ENUM:
		return;
	case TY_SLICE:
		ro_elem_ok(c, at, t->elem);
		return;
	case TY_OPTION:
		if (t->elem->kind != TY_PTR) {
			ro_elem_ok(c, at, t->elem);
			return;
		}
		break;
	case TY_STRUCT:
		for (f = t->fields; f; f = f->next) {
			if (f->type->kind == TY_SLICE && !f->type->ro)
				cerr(c, at, E1012, "a read-only []%s can't hold its field %s, a writable %s", t->name,
				     f->name, f->type->name);
			ro_elem_ok(c, at, f->type);
		}
		return;
	default:
		break;
	}
	cerr(c, at, E1013, "a read-only []T can't hold %s: it could be written through once read out", t->name);
}

/* What a t read out of a const place (through a const &T) is: t made
 * const, deeply (a slice a const []U, a pointer a const &U), or NULL if it
 * can't be: it holds what a copy could be written through that has no const
 * form of the same C type (a map, a channel, a function or interface value,
 * a [][]U, a struct with a writable slice or pointer). */
static struct type *constify(struct checker *c, struct type *t)
{
	const struct field *f;
	struct type *k;

	switch (t->kind) {
	case TY_VOID: case TY_INT: case TY_FLOAT: case TY_BOOL: case TY_STRING: case TY_DEC: case TY_ID:
	case TY_PARAM: case TY_CNAME: /* a C struct's fields are read-only from G */
		return t;
	case TY_PTR:
		return t->ro ? t : type_ptr_as(c->a, t, t->elem, 1);
	case TY_SLICE:
		if (t->ro)
			return t;
		return type_cslice(c->a, t->elem); /* its elements are const places; the same C type */
	case TY_OPTION:
		if (t->elem->kind == TY_PTR) /* ?&T: a nullable pointer, the same C type as ?const &T */
			return type_option(c->a, constify(c, t->elem));
		return constify(c, t->elem) == t->elem ? t : NULL;
	case TY_STRUCT: case TY_ENUM: /* a copy: each field must already be const */
		for (f = t->fields; f; f = f->next)
			if (f->type && f->type != &ty_void && ((k = constify(c, f->type)) == NULL || k != f->type))
				return NULL;
		return t;
	case TY_FN: /* a function value that writes nothing it is bound to: a copy writes nothing */
		return t->marked && !t->wctx ? t : NULL;
	case TY_IFACE: { /* one whose methods all only read their receiver: the same */
		const struct field *f;

		for (f = t->fields; f; f = f->next)
			if (!f->type->marked || f->type->wctx)
				return NULL;
		return t;
	}
	default:
		return NULL;
	}
}

/* is argument a read only
 * here (a read-only view, or a place reached through one)? */
static int arg_ro(const struct node *a)
{
	const struct type *t = a->ty;

	if (t && t->kind == TY_OPTION)
		t = t->elem;
	return (t && (t->kind == TY_PTR || t->kind == TY_SLICE) && t->ro) || a->roplace || ro_path(a) ||
	       (a->kind == N_IDENT && a->sym && a->sym->ro);
}

/* n is the value of the return being checked, or a branch of an if or match
 * expression that is (a return's value is given on as it was given, and so
 * is each branch of it) */
static int is_ret(const struct checker *c, const struct node *n)
{
	return n == c->ret_value || n->retarm;
}

/* n, a call's result (or its unwrapping, f(x)? and f(x) or { }) of type t,
 * may come from the read-only argument src: it is read-only too (a result
 * is what you gave it, as you gave it). Its read-only view, or, if it has
 * none, read only in place (a path's base, a binding without mut, an
 * argument for a read-only parameter, or returned: returning gives it on
 * as it was given). */
static struct type *res_apply(struct checker *c, struct node *n, struct type *t, const struct node *src)
{
	struct type *k = constify(c, t);

	n->wty = t;
	n->rosrc = src;
	n->roplace = 1;
	if (k)
		return n->ty = k;
	if (t->kind == TY_RESULT || t->kind == TY_OPTION)
		return t; /* (unwrapped by ? or or { }: there) */
	if (c->path_base != n && !is_ret(c, n))
		marks_note(c, src), cerr(c, n, E1014, "this result may come from what is read-only here, so it is read-only too (%s holds what a "
		     "copy could write through): read its parts in place, or give the call a writable argument", t->name);
	return t;
}

/* After a call of a user function to n with result type t (recv: the
 * receiver of a method, or NULL): read-only if an argument its type says it
 * may come from is (type_source) */
static struct type *res_view(struct checker *c, struct node *n, struct type *t, const struct node *recv)
{
	const struct node *a, *src = NULL;

	if (!t || !c->fn || mkmuted("rescall"))
		return t;
	n->rescall = 1;
	n->rrecv = recv;
	if (recv && recv->ty && arg_ro(recv) && type_source(recv->ty, t))
		src = recv;
	for (a = n->call.args; a && !src; a = a->next)
		if (a->ty && arg_ro(a) && type_source(a->ty, t))
			src = a;
	return src ? res_apply(c, n, t, src) : t;
}

/* (item 2): the type of the value n as written, without the
 * read-only views of names (a parameter or local not mut, a result read-only
 * because an argument was): what returning n gives on. Read-only by nature
 * (a constant table, a field or element declared const, s.bytes(), a
 * function returning const) stays so. */
static struct arena *decl_arena; /* (check_file's) */

static struct type *decl_type(const struct node *n, int depth)
{
	struct type *t;
	const struct field *f;
	const struct sym *y;

	if (depth > 32)
		return n->ty;
	switch (n->kind) {
	case N_IDENT:
		y = n->sym;
		if (!y || y->kind != SYM_VAR || !y->decl)
			return n->ty;
		if (y->decl->kind == N_PARAM && y->decl->ty) {
			t = y->decl->ty; /* (a receiver not mut is declared const &T under the marks: its view; one
			                    written const &T stays so) */
			return t->kind == TY_PTR && t->ro && !y->decl->param.is_mut && y->decl->param.type &&
			       y->decl->param.type ? type_ptr_as(decl_arena, t, t->elem, 0) : t;
		}
		if (y->decl->kind == N_LET && !y->decl->let.is_mut && y->decl->let.value)
			return decl_type(y->decl->let.value, depth + 1);
		if (y->decl->kind == N_FOR && y->decl->sym == y && y->decl->for_.coll) {
			t = decl_type(y->decl->for_.coll, depth + 1);
			return t && t->kind == TY_SLICE && !t->ro ? t->elem : n->ty;
		}
		return n->ty;
	case N_FIELD:
		t = decl_type(n->field.base, depth + 1);
		if (t && t->kind == TY_PTR && !t->ro)
			t = t->elem;
		if (!t || (t->kind != TY_STRUCT))
			return n->ty;
		for (f = t->fields; f; f = f->next)
			if (strcmp(f->name, n->field.name) == 0)
				return f->type;
		return n->ty;
	case N_INDEX:
		t = decl_type(n->index.base, depth + 1);
		return t && t->kind == TY_SLICE && !t->ro ? t->elem : n->ty;
	case N_SLICE:
		t = decl_type(n->slice.base, depth + 1);
		return t && t->kind == TY_SLICE && !t->ro ? t : n->ty;
	case N_UNARY:
		if (n->unary.op != T_STAR)
			return n->ty;
		t = decl_type(n->unary.operand, depth + 1);
		return t && t->kind == TY_PTR && !t->ro ? t->elem : n->ty;
	case N_CALL: case N_PROP: case N_OR:
		return n->wty ? n->wty : n->ty;
	default:
		return n->ty;
	}
}

/* n reads t out of a const place: it is a const place too, and what it
 * gives is const. If t can't be made const, n can only be read on, as the
 * base of a path (n.f, n[i], n.len, a method), not read out whole. */
static struct type *roread(struct checker *c, struct node *n, struct type *t)
{
	struct type *k = constify(c, t);

	n->roplace = 1;
	if (k)
		return k;
	if (is_ret(c, n) && c->fn && !mkmuted("retro") && decl_type(n, 0) == t)
		return t; /* returned: given on as it was given (item 2) */
	if (c->path_base != n)
		marks_note(c, n), cerr(c, n, E1015, "%s can't be copied whole out of what is read-only: the copy could write what it shares (a map, "
		     "channel, function or interface value, or a writable slice or pointer in a struct); "
		     "read its parts in place (x.f, x[i], x.len)", t->name);
	return t;
}

/* Is base, a path's base, reached through a const &T (or one itself, the
 * pointer a field is read through)? */
static int ro_base(const struct node *base)
{
	return base->roplace || (base->ty && base->ty->kind == TY_PTR && base->ty->ro);
}

/* y is bound to a t read out of e (x := e, for x in e, if x := e, a match
 * arm's x): if e is a const place, so is y; what y holds is made const,
 * or, if it can't be, y is read only in place (y->ro). The type to bind. */
static struct type *ro_bind(struct checker *c, const struct node *e, struct type *t, int *ro)
{
	struct type *k;

	*ro = 0;
	if (!e->roplace && !(e->ty && (e->ty->kind == TY_PTR || e->ty->kind == TY_SLICE) && e->ty->ro))
		return t; /* (for x in xs, xs a const []T: x an element of it) */
	if ((k = constify(c, t)))
		return k;
	*ro = 1;
	return t;
}

/* what the body of fn
 * sees of parameter p when p isn't mut: its read-only view (const &T,
 * const []T, a struct of such), or, if it has none, its type read only in
 * place (*ro). Its type as the function's signature and C see it is
 * unchanged. Channels are left as they are, and so are pointers to C
 * types and &void, which G can't write through anyway. Function and
 * interface values carry marks of their own (stage B): read-only, one
 * that writes what it is bound to can't be called. */
int marks_exempt(const struct type *u)
{
	if (u->kind == TY_OPTION)
		u = u->elem;
	if (mkmuted("exempt"))
		return 0;
	return u->kind == TY_CHAN || (u->kind == TY_PTR && (u->elem->kind == TY_CNAME || u->elem == &ty_void));
}

/* A parameter or receiver of a type that is copied whole (a number, string, enum, or a struct that holds no
 * slice, list, map or pointer) is the function's own: it may be changed (a scratch variable) and the caller
 * never sees it, so it takes no mut, and mut on it is an error (0.28.0). */
static int is_value_type(const struct type *t)
{
	const struct field *f;

	switch (t->kind) {
	case TY_BOOL: case TY_INT: case TY_FLOAT: case TY_STRING: case TY_DEC: case TY_VOID:
		return 1;
	case TY_OPTION:
		return t->elem && is_value_type(t->elem);
	case TY_STRUCT: case TY_ENUM:
		for (f = t->fields; f; f = f->next)
			if (!f->type || !is_value_type(f->type))
				return 0;
		return 1;
	default:
		return 0;
	}
}

static struct type *marks_view(struct checker *c, const struct node *fn, const struct node *p, int *ro)
{
	struct type *t = p->ty, *k;

	*ro = 0;
	if (!fn->fn.marks || p->param.is_mut || !t || mkmuted("view"))
		return t;
	if (is_value_type(t)) /* its own copy */
		return t;
	if (marks_exempt(t))
		return t;
	if ((k = constify(c, t)))
		return k;
	*ro = 1;
	return t;
}

/* the parameters of ps a keep mark matters on: those that may point into an arena, and pointers */
static unsigned long long keep_rel(struct type **ps, int n)
{
	unsigned long long rel = 0;
	int i;

	for (i = 0; i < n && i < 64; i++)
		if (keep_relevant(ps[i]))
			rel |= 1ull << i;
	return rel;
}

/* the fn type of ps -> ret that writes only through the
 * parameters in pmut, stores data it makes only through those in pinto,
 * keeps or returns only those in pkeep (of those that may point into an
 * arena) and, if wctx, writes what it is bound to (2: stores there too)
 * (marks on parameters nothing can be written through don't matter) */
static struct type *fn_marked(struct checker *c, struct type **ps, int n, struct type *ret, unsigned long long pmut,
                              unsigned long long pinto, unsigned long long pkeep, int wctx)
{
	unsigned long long rel = 0;
	int i;

	for (i = 0; i < n && i < 64; i++)
		if (!marks_exempt(ps[i]) && constify(c, ps[i]) != ps[i])
			rel |= 1ull << i;
	return type_fn_marked(c->a, ps, n, ret, pmut, pinto, pkeep & keep_rel(ps, n), rel, wctx);
}

/* does calling a value of fn type ft write what the value holds (its
 * context, an interface's receiver)? Unmarked: maybe */
static int writes_ctx(const struct type *ft)
{
	return !ft->marked || ft->wctx;
}

/* may calling a value of fn type ft store data it makes in what the value
 * holds (fn (into)(...), fn (into) m())? Unmarked: maybe */
static int into_ctx(const struct type *ft)
{
	return !ft->marked || ft->wctx == 2;
}

/* Does method m only read its receiver:
 * one not marked mut? */
static int recv_reads(const struct sym *m)
{
	const struct node *r = m->decl->fn.recv;

	return (r->ty->kind == TY_PTR && r->ty->ro) || (!r->param.is_mut && !mkmuted("recvread"));
}

/* x in x.f, x[i], x[a..b], x.m(): checked as a path's base */
static struct type *check_base(struct checker *c, struct node *base)
{
	const struct node *saved = c->path_base;
	struct type *t;

	c->path_base = base;
	t = check_expr(c, base, NULL);
	c->path_base = saved;
	return t;
}

static struct type *resolve_type(struct checker *c, const struct node *n)
{
	struct sym *y;

	switch (n->kind) {
	case N_TNAME:
		if (n->ident.mod) {
			struct sym *m = module_sym(c, n, n->ident.mod);

			y = lookup_in(c, m->mod, n->ident.name);
			if (!y || y->kind != SYM_TYPE)
				cerr(c, n, E1016, "module %s has no type '%s'", m->name, n->ident.name);
			check_pub(c, n, m, y);
		} else {
			y = lookup(c, n->ident.name);
			if (y && y->kind == SYM_BUILTIN && strcmp(y->name, "cell") == 0) {
				if (!n->ident.targs || n->ident.targs->next)
					cerr(c, n, E1017, "cell takes one type argument: cell[T]");
				owner_list(c, n, "cell", resolve_value_type(c, n->ident.targs));
				return cell_type(c, resolve_value_type(c, n->ident.targs));
			}
			if (y && y->kind == SYM_BUILTIN && strcmp(y->name, "slab") == 0) {
				if (!n->ident.targs || n->ident.targs->next)
					cerr(c, n, E1018, "slab takes one type argument: slab[T]");
				owner_list(c, n, "slab", resolve_value_type(c, n->ident.targs));
				return slab_type(c, resolve_value_type(c, n->ident.targs));
			}
			/* id[T], a slab's handle: a type name only here (id stays free for variables) */
			if (strcmp(n->ident.name, "id") == 0 && n->ident.targs && (!y || y->kind != SYM_TYPE)) {
				if (n->ident.targs->next)
					cerr(c, n, E1019, "id takes one type argument: id[T], a handle of a slab[T]");
				return type_id(c->a, resolve_value_type(c, n->ident.targs));
			}
			/* list[T], a growable list: a type name only here (list stays free for variables) */
			if (strcmp(n->ident.name, "list") == 0 && n->ident.targs && (!y || y->kind != SYM_TYPE)) {
				if (n->ident.targs->next)
					cerr(c, n, E1020, "list takes one type argument: list[T]");
				return type_list(c->a, resolve_value_type(c, n->ident.targs));
			}
			if (!y || y->kind != SYM_TYPE)
				outer_type(c, n, n->ident.name);
		}
		if (y->gen || n->ident.targs) {
			struct type *args[16];
			const struct node *a;
			int k = 0;

			if (!y->gen)
				cerr(c, n, E1021, "%s is not generic: it takes no type arguments", y->name);
			if (!n->ident.targs)
				cerr(c, n, E1022, "%s is generic: give its type arguments, %s[...]", y->name, y->name);
			for (a = n->ident.targs; a; a = a->next) {
				if (k == 16)
					cerr(c, a, E1023, "too many type arguments");
				args[k++] = resolve_value_type(c, a);
			}
			if (k != generic_arity(y->gen))
				cerr(c, n, E1024, "%s takes %d type argument%s, got %d", y->name, generic_arity(y->gen),
				     generic_arity(y->gen) == 1 ? "" : "s", k);
			return inst_struct(c, y->gen, args, n);
		}
		if (y->type == &ty_decimal)
			uses_decimal = 1;
		return y->type;
	case N_TCNAME:
		if (strcmp(n->ident.name, "void") == 0)
			return &ty_void; /* &C.void is &void */
		return type_cname(c->a, n->ident.name);
	case N_TPTR:
		return type_ptr(c->a, resolve_type(c, n->type.elem));
	case N_TSLICE:
		return type_slice(c->a, resolve_value_type(c, n->type.elem));
	case N_TMAP: {
		struct type *k = resolve_value_type(c, n->type.key), *v = resolve_value_type(c, n->type.elem);

		if (k->kind != TY_INT && k != &ty_string && k != &ty_bool && k->kind != TY_PTR && k != &ty_decimal &&
		    k->kind != TY_ID && !(k->kind == TY_PARAM && k->constraint == CON_KEY))
			cerr(c, n->type.key, E1025, "map keys must be integers, strings, bools, pointers or ids, got %s%s", k->name,
			     k->kind == TY_PARAM ? " (constrain it: [T: key])" : "");
		owner_list(c, n->type.elem, "map", v);
		type_slice(c->a, k);  /* keys() */
		type_option(c->a, v); /* get() */
		return type_map(c->a, k, v);
	}
	case N_TCHAN: {
		struct type *e = resolve_value_type(c, n->type.elem);

		if (!sendable(e))
			cerr(c, n->type.elem, E1026, "a channel's values are copied between tasks: %s can't hold pointers, maps or "
			     "channels", e->name);
		type_option(c->a, e); /* recv() */
		return type_chan(c->a, e);
	}
	case N_TOPT:
		return type_option(c->a, resolve_type(c, n->type.elem)); /* ?&T: a nullable pointer; others: values */
	case N_TFN: {
		struct type *ps[64];
		struct node *p;
		int k = 0;

		for (p = n->fn.params; p; p = p->next) {
			if (k == 64)
				cerr(c, p, E1027, "too many parameters in a function type");
			ps[k++] = resolve_value_type(c, p);
		}
		{
			struct type *ft;

			if (n->fn.marks) /* marked: fn(mut T) writes through that one, fn (mut)(T) its context */
				ft = fn_marked(c, ps, k, n->fn.ret ? resolve_ret_type(c, n->fn.ret) : &ty_void, n->fn.pmut,
				               n->fn.pinto, n->fn.pkeep, n->fn.wctx);
			else
				ft = type_fn(c->a, ps, k, n->fn.ret ? resolve_ret_type(c, n->fn.ret) : &ty_void);
			return n->fn.nowait ? type_fn_nowait(c->a, ft) : ft; /* nowait fn(...): calling it never waits */
		}
	}
	case N_TRES:
		cerr(c, n, E1028, "!T types are only allowed as function return types");
	default:
		break;
	}
	cerr(c, n, E1029, "not a type");
	return NULL; /* not reached */
}

static struct type *resolve_value_type(struct checker *c, const struct node *n)
{
	struct type *t = resolve_type(c, n);

	if (t == &ty_void)
		cerr(c, n, E1030, "void is only allowed behind a pointer (&void); omit the return type for void functions");
	return t;
}

static struct type *resolve_ret_type(struct checker *c, const struct node *n)
{
	if (n->kind == N_TRES)
		return type_result(c->a, n->type.elem ? resolve_value_type(c, n->type.elem) : &ty_void);
	if (n->kind == N_TOPT)
		return type_option(c->a, resolve_value_type(c, n->type.elem));
	return resolve_value_type(c, n);
}

/* ---- expressions ---- */

/* a literal as a decimal: exact, or an error */
static void dec_lit(struct checker *c, const struct node *n)
{
	uint32_t m[3];
	int scale;

	while (n->kind == N_UNARY)
		n = n->unary.operand;
	if (!dec_lit_value(n->raw.text, m, &scale))
		cerr(c, n, E1031, "decimal %s needs more than 28 digits or 28 places", n->raw.text);
}

/* Untyped literal: takes an integer `want` if it fits, a float `want` as is, else int. */
static struct type *check_int_lit(struct checker *c, const struct node *n, uint64_t v, int neg,
                                  struct type *want)
{
	struct type *t;

	if (want && want->kind == TY_PARAM && want->constraint == CON_NUMBER)
		return want; /* fits or not: each instance checks it again */
	if (want && want->kind == TY_FLOAT)
		return want;
	if (want == &ty_decimal) {
		dec_lit(c, n);
		return want;
	}
	t = want && want->kind == TY_INT ? want : &ty_int;
	if (!type_fits(t, v, neg))
		cerr(c, n, E1032, "constant %s%llu overflows %s", neg ? "-" : "", (unsigned long long)v, t->name);
	return t;
}

/* A negative constant (-1, or a const folded to one): an index or length
 * that can only fail. */
static int neg_const(const struct node *e)
{
	uint64_t v;

	return e->kind == N_UNARY && e->unary.op == T_MINUS && e->unary.operand->kind == N_INT &&
	       int_lit_value(e->unary.operand->raw.text, &v) && v != 0;
}

/* An index or slice bound: any integer type (a literal is an int). */
static void check_index(struct checker *c, struct node *e)
{
	struct type *t = check_expr(c, e, &ty_int);

	if (!is_int(t))
		cerr(c, e, E1033, "index must be an integer, got %s", t->name);
	if (neg_const(e))
		cerr(c, e, E1034, "a negative index is always out of range");
}

/* An expression read as a type: int, m.T, Stack[int], &Node (what f[x]
 * can hold when f is a generic function); NULL if it can't be one. */
static struct node *expr_as_type(struct checker *c, const struct node *e)
{
	struct node *t = ARENA_NEW(c->a, struct node), *inner;

	*t = *e;
	t->next = NULL;
	t->ty = NULL;
	t->sym = NULL;
	switch (e->kind) {
	case N_IDENT:
		t->kind = N_TNAME;
		return t;
	case N_FIELD:
		if (e->field.base->kind != N_IDENT)
			return NULL;
		t->kind = N_TNAME;
		t->ident.mod = e->field.base->ident.name;
		t->ident.name = e->field.name;
		t->ident.targs = e->field.targs;
		return t;
	case N_INDEX:
		if (!(t = expr_as_type(c, e->index.base)) || t->ident.targs || !(inner = expr_as_type(c, e->index.index)))
			return NULL;
		t->ident.targs = inner;
		return t;
	case N_UNARY:
		if (e->unary.op != T_AMP || !(inner = expr_as_type(c, e->unary.operand)))
			return NULL;
		t->kind = N_TPTR;
		t->type.elem = inner;
		return t;
	default:
		return NULL;
	}
}

/* n is base[x] with base naming a generic function: make n the base, with
 * x as its type argument (1), or leave it an index (0). */
static int targs_by_index(struct checker *c, struct node *n)
{
	struct node *b = n->index.base, *next = n->next, *t;
	const struct sym *y = NULL;

	if (!n->index.index) /* c[]: a cell's value, never type arguments */
		return 0;
	if (b->kind == N_IDENT && !is_c_ref(b) && !b->ident.targs)
		y = lookup(c, b->ident.name);
	else if (b->kind == N_FIELD && b->field.base->kind == N_IDENT && !b->field.targs)
		y = qualified(c, b);
	check_poison(c, y);
	if (y && y->kind == SYM_FN && !y->gen)
		cerr(c, n, E1035, "%s is not generic: it takes no type arguments (or indexes)", y->name);
	if (y && y->kind == SYM_BUILTIN && (strcmp(y->name, "cell") == 0 || strcmp(y->name, "slab") == 0) &&
	    b->kind == N_IDENT) {
		if (!(t = expr_as_type(c, n->index.index)))
			cerr(c, n->index.index, E1036, "%s's brackets hold its type: %s[T](%s)", y->name, y->name,
			     y->name[0] == 'c' ? "v" : "");
	} else if (!y || y->kind != SYM_FN || !y->gen) {
		return 0;
	}
	if (y->kind == SYM_FN && !(t = expr_as_type(c, n->index.index)))
		cerr(c, n->index.index, E1037, "%s is generic: its brackets hold type arguments", y->name);
	*n = *b;
	n->next = next;
	if (n->kind == N_IDENT)
		n->ident.targs = t;
	else
		n->field.targs = t;
	return 1;
}

/* In &T(p): the type T if callee names one (T, m.T, or a C.name that isn't
 * a declared C function or constant), else NULL. */
static struct type *conv_target(struct checker *c, struct node *callee)
{
	struct sym *y;

	if (callee->kind == N_IDENT && !is_c_ref(callee)) {
		y = lookup(c, callee->ident.name);
		return y && y->kind == SYM_TYPE ? y->type : NULL;
	}
	if (callee->kind != N_FIELD)
		return NULL;
	if (is_c_ref(callee->field.base)) {
		if (find_cfn(c, callee->field.name))
			return NULL;
		return strcmp(callee->field.name, "void") == 0 ? &ty_void : type_cname(c->a, callee->field.name);
	}
	y = qualified(c, callee);
	return y && y->kind == SYM_TYPE ? y->type : NULL;
}

/* &T(p) / ?&T(p): reinterpret a pointer (milestone 17b). The source must be
 * &void (or ?&void for ?&T), or both sides C types: gxc can't check the
 * claim, so it stays rare and visible. n becomes a PCAST of the argument. */
static struct type *pcast(struct checker *c, struct node *n, struct node *arg, struct type *t, struct type *to)
{
	struct node *next = n->next;
	const struct type *pt = is_ptropt(to) ? to->elem : to, *ft;

	if (t == &ty_none)
		cerr(c, arg, E1038, "use %s(none) for a typed none", to->name);
	if (is_ptropt(t) && !is_ptropt(to))
		cerr(c, arg, E1039, "%s may be none; unwrap it with or { } first, or convert to ?%s", t->name, to->name);
	ft = is_ptropt(t) ? t->elem : t;
	if (ft == pt)
		cerr(c, arg, E1040, "this is already %s; no conversion needed", pt->name);
	if (ft->kind != TY_PTR)
		cerr(c, arg, E1041, "cannot convert %s to %s: only pointers convert", t->name, to->name);
	if (ft->elem != &ty_void && !(ft->elem->kind == TY_CNAME && pt->elem->kind == TY_CNAME))
		cerr(c, arg, E1042, "cannot convert %s to %s: pointers convert from &void (or between C types)",
		     t->name, to->name);
	if (ft->ro && ft->kind == TY_PTR) /* what a read-only pointer reaches stays read-only, as any type */
		to = constify(c, to);
	*n = *arg;
	n->next = next;
	wrap_node(c, n, N_PCAST, to);
	return to;
}

static struct type *check_pcast(struct checker *c, struct node *n, struct node *call, struct type *to)
{
	struct node *arg = call->call.args;

	if (!arg || arg->next)
		cerr(c, call, E1043, "pointer conversion to %s takes exactly one argument", to->name);
	if (to->elem == &ty_void)
		cerr(c, call, E1044, "any pointer converts to %s by itself; no conversion needed", to->name);
	return pcast(c, n, arg, check_expr(c, arg, NULL), to);
}

static struct type *check_unary(struct checker *c, struct node *n, struct type *want)
{
	struct node *x = n->unary.operand;
	struct type *t;
	uint64_t v;

	switch (n->unary.op) {
	case T_MINUS:
		if (x->kind == N_INT) {
			if (!int_lit_value(x->raw.text, &v) && want != &ty_decimal) /* a decimal holds 96 bits */
				cerr(c, x, E1045, "integer literal %s is too large", x->raw.text);
			return set(x, check_int_lit(c, n, v, 1, want));
		}
		t = check_expr(c, x, want);
		if (!is_num(t))
			cerr(c, n, E1046, "operator - needs a number, got %s", t->name);
		if (t->kind == TY_INT && !t->is_signed)
			cerr(c, n, E1047, "operator - on unsigned %s overflows for all but 0 (-%%x wraps)", t->name);
		return t;
	case T_SUBW:
		t = check_expr(c, x, want);
		if (!is_int(t))
			cerr(c, n, E1048, "operator -%% needs an integer, got %s", t->name);
		return t;
	case T_NOT:
		t = check_expr(c, x, &ty_bool);
		if (t != &ty_bool)
			cerr(c, n, E1049, "operator ! needs bool, got %s", t->name);
		return t;
	case T_TILDE:
		t = check_expr(c, x, want);
		if (!is_int(t))
			cerr(c, n, E1050, "operator ~ needs an integer, got %s", t->name);
		return t;
	case T_AMP:
		if (x->kind == N_CALL && (t = conv_target(c, x->call.callee)))
			return check_pcast(c, n, x, type_ptr(c->a, t));
		if (x->kind == N_SLIT) /* &T{...}: a new T in the current arena */
			return type_ptr(c->a, check_expr(c, x, NULL));
		if (x->kind == N_FIELD && x->field.base->kind == N_IDENT) { /* &Enum.Variant */
			t = check_expr(c, x, NULL);
			if (x->field.base->sym && x->field.base->sym->kind == SYM_TYPE)
				return type_ptr(c->a, t);
		}
		if (x->kind == N_INDEX || x->kind == N_FIELD)
			return check_elem_addr(c, n, x);
		if (x->kind != N_IDENT)
			cerr(c, n, E1051, "can only take the address of a variable or a slice element (&a[i]), "
			     "or allocate with &T{...}");
		t = check_base(c, x);
		if (x->kind != N_IDENT || x->sym->kind != SYM_VAR)
			cerr(c, n, E1051, "can only take the address of a variable or a slice element (&a[i]), "
			     "or allocate with &T{...}");
		if (x->sym->borrowed)
			cerr(c, n, E1052, "'%s' names a map entry, read in place (the map may move it); copy it to take its "
			     "address (mut y := %s)", x->sym->name, x->sym->name);
		x->sym->addr_taken = 1;
		x->sym->amp_taken = 1;
		return x->sym->is_mut && !x->sym->ro ? type_ptr(c->a, t) :
		       type_cptr(c->a, t); /* nothing writes through it */
	case T_STAR:
		t = mkmuted("derefbase") ? check_expr(c, x, NULL) : check_base(c, x); /* (*p: a step of a path, not p
		                                                                         read out whole: no writer) */
		if (t->kind != TY_PTR)
			cerr(c, n, is_ptropt(t) ? E1053 : E1054,
			     is_ptropt(t) ? "cannot dereference %s; unwrap it with or { } first" : "cannot dereference non-pointer %s", t->name);
		if (t->elem == &ty_void)
			cerr(c, n, E1055, "cannot dereference &void");
		return t->ro ? roread(c, n, t->elem) : t->elem;
	default:
		break;
	}
	cerr(c, n, E1056, "bad unary operator");
	return NULL; /* not reached */
}

/* &a[i], &a[i].f (milestone 35): the address of a slice element, given to
 * a call and never kept. a is a mut local whose own address is never taken
 * (checked by the escape walk), so while the call runs nothing can reach a's
 * header to grow it, and the pointer can't be left at the old elements. */
static struct type *check_elem_addr(struct checker *c, struct node *n, struct node *x)
{
	struct type *t = check_expr(c, x, NULL);
	const struct node *p = x, *r;
	const struct type *bt;

	for (; p->kind == N_FIELD; p = p->field.base)
		if (!p->field.base->ty || p->field.base->ty->kind == TY_PTR)
			cerr(c, n, E1051, "can only take the address of a variable or a slice element (&a[i]), "
			     "or allocate with &T{...}");
	if (p->kind != N_INDEX)
		cerr(c, n, E1051, "can only take the address of a variable or a slice element (&a[i]), "
		     "or allocate with &T{...}");
	bt = p->index.base->ty;
	if (bt->kind == TY_MAP)
		cerr(c, n, E1057, "can't point into a map; copy the value out and store it back");
	if (bt->kind == TY_SLICE && bt->ro)
		cerr(c, n, E1058, "can't take an element's address in %s%s", bt->name, rosfx(bt));
	if (bt->kind != TY_SLICE)
		cerr(c, n, E1059, "can only take the address of a slice element, not of an element of %s", bt->name);
	r = p->index.base;
	if (list_place(r) && r->unary.operand->kind == N_IDENT && r->unary.operand->sym &&
	    r->unary.operand->sym->kind == SYM_VAR) { /* &l[i] of a local list: as a local slice's (its view is
	                                                 the call's: stage B) */
		r = r->unary.operand;
		goto local;
	}
	for (; r->kind == N_FIELD; r = r->field.base)
		if (r->field.base->ty->kind == TY_PTR)
			cerr(c, n, E1060, "&...[i] needs the slice in a local variable: this one is reached through a pointer, "
			     "so the call could grow it and leave the pointer at the old elements (copy the element "
			     "out and store it back, or call a &T method on it)");
	if (r->kind == N_INDEX)
		cerr(c, n, E1061, "&...[i] takes one index: the inner slice lives in another slice's elements, which "
		     "another argument could reach and grow (copy the element out and store it back)");
	if (r->kind != N_IDENT || !r->sym || r->sym->kind != SYM_VAR)
		cerr(c, n, E1062, "&...[i] needs the slice in a local variable");
	if (!r->sym->is_mut && ro_path(r))
		cerr(c, n, E1063, "cannot take the address of an element of read-only '%s'; declare it with mut", r->sym->name);
local:
	mut_use(r); /* a writable element's address: a writer of the slice */
	if (c->elem_arg != n)
		cerr(c, n, E1064, "&%s[i] can only be passed to a call: kept, it could be left at the old elements once a "
		     "push moves them", r->sym->name);
	if (c->in_defer)
		cerr(c, n, E1065, "&%s[i] can't be passed to a deferred call: '%s' may grow before it runs", r->sym->name,
		     r->sym->name);
	n->unary.elem = 1;
	return type_ptr(c->a, t);
}

/* Both operands must have the same type. A literal adopts the other side's type. */
/* an operand of == or != : compared where it is, not read out whole (a read-only struct holding a
 * slice compares, or is refused as not comparable, without being copied out) */
static struct type *check_compared(struct checker *c, struct node *n, struct type *want)
{
	const struct node *saved = c->path_base;
	struct type *t;

	c->path_base = n;
	t = check_expr(c, n, want);
	c->path_base = saved;
	return t;
}

static struct type *check_operands(struct checker *c, struct node *n, struct type *want)
{
	struct node *l = n->bin.lhs, *r = n->bin.rhs;
	struct type *lt, *rt;
	struct type *(*chk)(struct checker *, struct node *, struct type *) =
		n->bin.op == T_EQ || n->bin.op == T_NE ? check_compared : check_expr;

	if (is_lit(l) && !is_lit(r)) {
		rt = chk(c, r, want);
		lt = chk(c, l, rt);
	} else {
		lt = chk(c, l, want);
		rt = chk(c, r, lt);
	}
	if (lt != rt && (n->bin.op == T_EQ || n->bin.op == T_NE)) {
		/* o.next == h: a link against a handle (or a pointer), each a word: the
		 * plain one compares as the option of it */
		if (lt->kind == TY_OPTION && lt->elem == rt && (rt->kind == TY_ID || rt->kind == TY_PTR)) {
			coerce(c, r, lt);
			return lt;
		}
		if (rt->kind == TY_OPTION && rt->elem == lt && (lt->kind == TY_ID || lt->kind == TY_PTR)) {
			coerce(c, l, rt);
			return rt;
		}
		if (lt->kind == TY_FN && rt->kind == TY_FN && strcmp(lt->cname, rt->cname) == 0 &&
		    (fn_fits(lt, rt) || fn_fits(rt, lt))) /* twins (a nowait fn and a plain one): the same function */
			return fn_fits(lt, rt) ? rt : lt;
		{ /* const &T against &T (or ?): the same address, whoever may write through it */
			const struct type *a = is_ptropt(lt) ? lt->elem : lt, *b = is_ptropt(rt) ? rt->elem : rt;

			if (a->kind == TY_PTR && b->kind == TY_PTR && a->elem == b->elem && is_ptropt(lt) == is_ptropt(rt))
				return lt;
		}
	}
	if (lt != rt)
		cerr(c, n, E1066, "mismatched types %s and %s in %s", lt->name, rt->name, tok_text(n->bin.op));
	return lt;
}

static void consume(struct node *e);
static void check_match(struct checker *c, struct node *n);

static struct type *check_binary(struct checker *c, struct node *n, struct type *want)
{
	enum tok_kind op = n->bin.op;
	struct type *t, *rt;

	switch (op) {
	case T_ANDAND:
	case T_OROR:
		t = check_operands(c, n, &ty_bool);
		if (t != &ty_bool)
			cerr(c, n, E1067, "operator %s needs bool operands, got %s", tok_text(op), t->name);
		return t;
	case T_EQ:
	case T_NE:
		if (n->bin.lhs->kind == N_NONE || n->bin.rhs->kind == N_NONE) {
			struct node *other = n->bin.lhs->kind == N_NONE ? n->bin.rhs : n->bin.lhs;
			struct node *nn = other == n->bin.lhs ? n->bin.rhs : n->bin.lhs;

			t = check_expr(c, other, NULL);
			if (t->kind != TY_OPTION)
				cerr(c, n, E1068, "only options (?T) can be compared with none, not %s", t->name);
			set(nn, t);
			return &ty_bool;
		}
		t = check_operands(c, n, NULL);
		consume(n->bin.lhs);
		consume(n->bin.rhs);
		if (!type_comparable(t)) {
			const struct field *f;

			for (f = t->kind == TY_STRUCT ? t->fields : NULL; f; f = f->next)
				if (!type_comparable(f->type))
					cerr(c, n, E1069, "cannot compare values of type %s: field '%s' has type %s",
					     t->name, f->name, f->type->name);
			cerr(c, n, E1070, "cannot compare values of type %s%s", t->name,
			     t->kind == TY_PARAM ? " (constrain it: [T: comparable])" : "");
		}
		return &ty_bool;
	case T_LT: case T_LE: case T_GT: case T_GE:
		t = check_operands(c, n, NULL);
		consume(n->bin.lhs);
		consume(n->bin.rhs);
		if (!is_ordered(t))
			cerr(c, n, E1071, "operator %s needs numbers or strings, got %s%s", tok_text(op), t->name,
			     t->kind == TY_PARAM ? " (constrain it: [T: ordered])" : "");
		return &ty_bool;
	case T_SHL:
	case T_SHR:
		t = check_expr(c, n->bin.lhs, want);
		rt = check_expr(c, n->bin.rhs, NULL);
		if (!is_int(t) || !is_int(rt))
			cerr(c, n, E1072, "shift needs integer operands, got %s and %s", t->name, rt->name);
		return t;
	case T_PERCENT: case T_AMP: case T_PIPE: case T_CARET:
	case T_ADDW: case T_SUBW: case T_MULW:
		t = check_operands(c, n, want);
		if (!is_int(t))
			cerr(c, n, E1073, "operator %s needs integers, got %s", tok_text(op), t->name);
		return t;
	case T_PLUS: case T_MINUS: case T_STAR: case T_SLASH:
		t = check_operands(c, n, want);
		if (!is_num(t) && !(op == T_PLUS && t == &ty_string))
			cerr(c, n, E1074, "operator %s needs numbers, got %s", tok_text(op), t->name);
		if (t == &ty_string) { /* concatenation copies both */
			consume(n->bin.lhs);
			consume(n->bin.rhs);
		}
		return t;
	default:
		break;
	}
	cerr(c, n, E1075, "bad binary operator");
	return NULL; /* not reached */
}

/* T(x): numeric conversion (literals must fit T), or string(&C.char / []u8 / u8). */
static struct type *check_conversion(struct checker *c, struct node *n, struct type *to)
{
	struct node *arg = n->call.args;
	struct type *from;

	if (to == &ty_string && arg && arg->next && !arg->next->next) { /* string(p, n): copies n bytes */
		from = check_expr(c, arg, NULL);
		if (from != char_ptr(c) && from != type_option(c->a, char_ptr(c)))
			cerr(c, arg, E1076, "string(p, n) needs a &C.char (or ?&C.char) p, got %s", from->name);
		if (!is_int(check_expr(c, arg->next, &ty_int))) /* often a C size_t */
			cerr(c, arg->next, E1077, "string(p, n) needs an integer length");
		return to;
	}
	if (!arg || arg->next)
		cerr(c, n, E1078, "conversion to %s takes exactly one argument%s", to->name,
		     to == &ty_string ? " (or string(p, n): n bytes from a C pointer)" : "");
	if (to == &ty_string) {
		from = check_expr(c, arg, NULL);
		if (is_list_t(from) && from->elem->elem == &ty_u8) { /* string(l): of its view */
			coerce(c, arg, from->ro ? type_cslice(c->a, &ty_u8) : from->elem);
			from = arg->ty;
		}
		if (from != char_ptr(c) && from != type_slice(c->a, &ty_u8) && from != type_cslice(c->a, &ty_u8) &&
		    from != &ty_u8)
			cerr(c, n, E1079, "string(...) needs &C.char, []u8 or u8, got %s", from->name);
		return to;
	}
	if (to->kind == TY_IFACE) { /* I(&x): the conversion an argument or assignment makes, written out */
		struct node *next = n->next;

		from = check_expr(c, arg, to);
		if (!fits(from, to)) {
			iface_hint(c, arg, from, to);
			cerr(c, arg, E1080, "cannot convert %s to %s", from->name, to->name);
		}
		coerce(c, arg, to);
		*n = *arg;
		n->next = next;
		return to;
	}
	if (n->call.callee->kind == N_IDENT && strchr(n->call.callee->ident.name, '%')) {
		/* u8%(x): an integer's low bits, two's complement (a literal as an int) */
		from = check_expr(c, arg, NULL);
		if (!is_int(from))
			cerr(c, n, E1081, "%s(x) needs an integer, got %s", n->call.callee->ident.name, from->name);
		return to;
	}
	if (!is_num(to))
		cerr(c, n, to->kind == TY_ID ? E1082 : E1083,
		     to->kind == TY_ID ? "cannot convert to %s: a slab's add() makes one" : "cannot convert to %s", to->name);
	from = check_expr(c, arg, to);
	if (from->kind == TY_ID && to == &ty_u64)
		return to; /* u64(h): the handle as a number (slot << 32 | generation), to print or to key */
	if (!is_num(from))
		cerr(c, n, E1084, "cannot convert %s to %s%s", from->name, to->name, from->kind == TY_ID ? " (only to u64)" : "");
	return to;
}

static void check_arg(struct checker *c, struct node *arg, struct type *param,
                      const char *prefix, const char *fname);

/* an argument of a call of a G or C function or a function value: it may be &a[i] */
static void check_call_arg(struct checker *c, struct node *arg, struct type *param,
                           const char *prefix, const char *fname)
{
	c->elem_arg = arg;
	check_arg(c, arg, param, prefix, fname);
}

/* an argument for parameter p of fn, called directly: a
 * parameter that isn't mut takes a read-only value, and one with no
 * read-only form a value read whole out of a const place (fn reads it only
 * in place) */
static void check_param_arg(struct checker *c, struct node *arg, const struct node *fn, const struct node *p,
                            const char *prefix, const char *fname)
{
	const struct node *saved = c->path_base, *saved_ro = c->ro_arg;
	int ro;
	struct type *t = mkmuted("arg") ? p->ty : marks_view(c, fn, p, &ro);

	if (mkmuted("arg"))
		ro = 0;
	if (ro && !mkmuted("inplace"))
		c->path_base = arg;
	if (ro || constify(c, t) == t) /* a reader takes it */
		c->ro_arg = arg;
	check_call_arg(c, arg, t, prefix, fname);
	c->path_base = saved;
	c->ro_arg = saved_ro;
}

static void check_arg(struct checker *c, struct node *arg, struct type *param,
                      const char *prefix, const char *fname)
{
	struct type *t = check_expr(c, arg, param);

	if (fits(t, param)) {
		coerce(c, arg, param);
		return;
	}
	if (t == &ty_string && param == char_ptr(c))
		cerr(c, arg, E1085, "cannot use string as &C.char in argument to %s%s; use .cstr()", prefix, fname);
	{
		const struct type *tp = is_ptropt(t) ? t->elem : t, *wp = is_ptropt(param) ? param->elem : param;

		if (tp->kind == TY_PTR && tp->ro && wp->kind == TY_PTR && !wp->ro && tp->elem == wp->elem)
			marks_note(c, arg), cerr(c, arg, E1086, "cannot use %s as %s in argument to %s%s: what is read-only can't be given where it may be written", t->name, param->name,
			                         prefix, fname);
	}
	iface_hint(c, arg, t, param);
	marks_note(c, arg);
	if (param->kind == TY_PTR && param->list && !param->ro && c->fn &&
	    (t->kind == TY_SLICE || (t->kind == TY_PTR && !t->list && t->elem->kind == TY_SLICE)) &&
	    (t->kind == TY_SLICE ? t : t->elem)->elem == param->elem->elem) /* a slice where a list is wanted */
		grow_note(c, arg->kind == N_UNARY && arg->unary.op == T_AMP ? arg->unary.operand : arg,
		          t->kind == TY_SLICE ? t : t->elem);
	fnmark_note(arg, t, param);
	cerr(c, arg, E1087, "cannot use %s as %s in argument to %s%s", t->name, param->name, prefix, fname);
}

/* The method name of struct st, or NULL. */
static struct sym *find_method(struct checker *c, const struct type *st, const char *name)
{
	struct sym *y;

	for (y = c->methods; y; y = y->next) {
		const struct type *rt = y->decl->fn.recv->ty;

		if ((rt->kind == TY_PTR ? rt->elem : rt) == st && strcmp(y->name, name) == 0)
			return y;
	}
	return NULL;
}

/* Whether st's method name failed to declare (the error is out): unwind quietly. */
static void check_failed_method(struct checker *c, const struct type *st, const char *name)
{
	const struct fmeth *m;

	for (m = c->failed_meths; m; m = m->next) {
		const struct node *t = m->fn->fn.recv->param.type;
		size_t k;

		while (t && t->kind == N_TPTR)
			t = t->type.elem;
		if (!t || t->kind != N_TNAME || strcmp(m->fn->fn.name, name) != 0)
			continue;
		k = strlen(t->ident.name);
		if (strncmp(st->name, t->ident.name, k) == 0 && (st->name[k] == 0 || st->name[k] == '['))
			unwind(c);
	}
}

static struct node *wrap_unary(struct checker *c, enum tok_kind op, struct node *x, struct type *t)
{
	struct node *n = node_new(c->a, N_UNARY, x->line, x->col);

	n->unary.op = op;
	n->unary.operand = x;
	n->ty = t;
	return n;
}

/* A &T method called on a T: the receiver must be a mutable place, as for
 * &x; for a const &T method, any place. */
static void check_recv_place(struct checker *c, const struct node *b, const struct node *at,
                             const struct type *st, const struct sym *m, int ro)
{
	int elem = 0;

	while (b->kind == N_FIELD || b->kind == N_INDEX) {
		const struct node *base = b->kind == N_FIELD ? b->field.base : b->index.base;

		elem |= b->kind == N_INDEX;
		if (base->ty->kind == TY_PTR)
			return; /* the place is behind a pointer */
		if (base->ty->kind == TY_MAP)
			cerr(c, at, E1088, "method %s.%s takes &%s, which can't point into a map; "
			     "copy the value out and store it back", st->name, m->name, st->name);
		b = base;
	}
	if (b->kind == N_UNARY && b->unary.op == T_STAR)
		return;
	if (b->kind != N_IDENT || !b->sym || b->sym->kind != SYM_VAR)
		cerr(c, at, E1089, "method %s.%s takes &%s; call it on a variable, not a temporary value",
		     st->name, m->name, st->name);
	if (!b->sym->is_mut && !ro)
		cerr(c, at, E1090, "method %s.%s takes &%s; declare '%s' with mut", st->name, m->name, st->name, b->sym->name);
	b->sym->addr_taken = 1;
	if (!elem)
		b->sym->amp_taken = 1;
}

/* stage C: where a []T that grows (base) is declared, a note saying to declare a list there
 * ("declare it list[T]", at the declaration's type, or at the let: what gx fix and listadd read) */
static void grow_note(struct checker *c, const struct node *base, struct type *t)
{
	const char *lt = type_list(c->a, t->elem)->name;
	const struct node *d;
	struct sym *y;

	if (base->kind == N_UNARY && base->unary.op == T_STAR) /* *p of a &[]T: p's target can't grow either */
		base = base->unary.operand;
	if (base->kind == N_IDENT && base->sym && (d = base->sym->decl) != NULL) {
		if (d->kind == N_PARAM && d->param.type)
			cnote(d->param.type, "'%s' grows: declare it %s", base->sym->name, lt);
		else if (d->kind == N_LET)
			cnote(d, "'%s' grows: make it a %s (mut %s := %s{...})", base->sym->name, lt, base->sym->name, lt);
		return;
	}
	if (base->kind == N_FIELD && base->field.base->ty) {
		const struct type *st = base->field.base->ty;
		const struct node *f;

		if (st->kind == TY_PTR)
			st = st->elem;
		if (st->kind != TY_STRUCT || st->gen || !(y = lookup_in(c, st->mod, st->name)) || !y->decl ||
		    y->decl->kind != N_STRUCT)
			return;
		for (f = y->decl->struct_.fields; f; f = f->next)
			if (f->param.name && strcmp(f->param.name, base->field.name) == 0 && f->param.type)
				cnote(f->param.type, "field '%s' grows: declare it %s", base->field.name, lt);
	}
}

static int is_list_t(const struct type *t)
{
	return t && t->kind == TY_PTR && t->list;
}

/* pop, insert, clear, take: a list's own methods (on *l, the checker's deref of l) */
static int is_list_m(const char *m)
{
	return !strcmp(m, "pop") || !strcmp(m, "insert") || !strcmp(m, "clear") || !strcmp(m, "take");
}

/* *l for a list l: what the checker makes of l.m(...) and l as a view */
static int list_place(const struct node *b)
{
	return b->kind == N_UNARY && b->unary.op == T_STAR && b->unary.operand->ty &&
	       b->unary.operand->ty->kind == TY_PTR && b->unary.operand->ty->list;
}

/* x.m(...) for a built-in method of x's type t: through a const &T, only
 * one that changes nothing (a slice's push, extend, sort and cptr, a map's
 * remove, a slab's add and remove, any channel operation change it), and a
 * map's or slab's get gives a value read out of it */
static void check_builtin_ro(struct checker *c, const struct node *callee, const struct type *t)
{
	static const char *const slice_m[] = { "push", "extend", "sort", "cptr", "pop", "insert", "clear", "take", NULL };
	static const char *const map_m[] = { "add", "remove", "set", NULL };
	const struct type *ro = ro_path(callee->field.base);
	const char *const *m = t->kind == TY_SLICE ? slice_m : t->kind == TY_MAP ? map_m : NULL;
	const char *name = callee->field.name;
	const char *const *w;

	for (w = m; w && *w; w++)
		if (strcmp(*w, name) == 0)
			mut_use(callee->field.base); /* push, delete...: written through */
	if (t->kind == TY_CHAN && (callee->field.base->kind != N_IDENT || (callee->field.base->sym && callee->field.base->sym->alias)))
		mut_use(callee->field.base); /* a channel in what it is read from */
	if (!ro || ro == t) /* a const []T itself: its own message, below */
		return;
	if (t->kind == TY_CHAN)
		marks_note(c, callee->field.base),
		cerr(c, callee, E1091, "%s() changes the channel, which is reached through %s%s", name, ro->name, rosfx(ro));
	for (; m && *m; m++)
		if (strcmp(*m, name) == 0)
			marks_note(c, callee->field.base), cerr(c, callee, E1092, "%s() would change %s, which is reached through %s%s", name, t->name,
			     ro->name, rosfx(ro));
	if (t->kind == TY_MAP && strcmp(name, "get") == 0 && !constify(c, t->elem))
		cerr(c, callee, E1093, "get() would copy a %s out of a map reached through %s, and the copy could be written "
		     "through; read it in place, with has(k) and m[k]", t->elem->name, ro->name);
}

/* what m.get(k) copies out of map (or slab) t: through a const view, the
 * value made const (check_builtin_ro refused one that can't be) */
static struct type *got_elem(struct checker *c, const struct node *callee, struct type *t)
{
	struct type *k;

	if (!ro_path(callee->field.base) || !(k = constify(c, t->elem)))
		return t->elem;
	return k;
}

/* is v a parameter or local holding a function or interface value
 * itself (or a name for one, f := g), not one read in place out of
 * something else (a field, an element, a loop's)? Calling it needs no mut:
 * its type says what the call writes, and a value that writes can't be
 * taken out of something read-only (roread), so it came from a writable
 * place */
static int own_value(const struct checker *c, const struct node *v)
{
	const struct sym *y = v->kind == N_IDENT ? v->sym : NULL;
	int k;

	if (!c->fn || !y || y->kind != SYM_VAR)
		return 0;
	for (k = 0; y->alias && k < 64; k++) {
		if (!y->decl || y->decl->kind != N_LET || !y->decl->let.value || y->decl->let.value->kind != N_IDENT)
			return 0;
		y = y->alias;
	}
	/* (a local bound in place to what is read-only, as a result read-only because an argument was: not
	 * its own) */
	return !y->alias && y->decl && (y->decl->kind == N_PARAM ||
	                                (y->decl->kind == N_LET && !(y->decl->let.value && y->decl->let.value->roplace)));
}

/* a call through v, a function or interface value (what: which), at at:
 * refused when v is reached through something read-only, since what the
 * value holds (a bound context, the pointer behind an interface) may be
 * what the read-only view reaches, and the call may write it */
static void check_call_ro(struct checker *c, const struct node *at, const struct node *v, const char *what,
                          const struct type *ft)
{
	if (!writes_ctx(ft)) /* it only reads what it holds: any view may call it */
		return;
	if (own_value(c, v) && !mkmuted("ownval")) /* its type says it writes what it holds: no mark */
		return;
	if (!mkmuted("callthrough"))
		mut_use(v); /* what it holds may be written: a writer of what it is read from */
	if (ro_path(v) || v->roplace)
		marks_note(c, v), cerr(c, at, E1094, "cannot call %s read through something read-only: what it holds (a pointer, a bound "
		     "context) may be what the read-only view reaches, and the call could change it", what);
}

/* x.m(...) or x.m, x read-only (a const &T, or reached through a const
 * []T or a const &T): m takes a const &T, or a T that has nothing a copy
 * could be written through */
static void check_recv_ro(struct checker *c, const struct node *at, const struct node *base, const struct sym *m,
                          const struct type *st)
{
	const struct type *rt = m->decl->fn.recv->ty;
	const struct type *ro = base->ty->kind == TY_PTR && base->ty->ro ? base->ty : ro_path(base);

	if (!ro || recv_reads(m))
		return;
	marks_note(c, base);
	if (rt->kind == TY_PTR && !rt->ro)
		cerr(c, at, E1095, "%s writes through its receiver (mut &%s), and %s is read-only", m->name, st->name,
		     ro->name);
	if (rt->kind != TY_PTR && constify(c, (struct type *)st) != st)
		cerr(c, at, E1096, "%s takes %s by value, and a copy of one read through %s could be written through (it "
		     "holds a writable slice, pointer or map); give the method a &%s receiver, read-only without mut",
		     m->name, st->name, ro->name, st->name);
}

/* x.m(args): the receiver is passed the way m declares it, by taking x's
 * address or by dereferencing a pointer. The base is rewritten to that, so
 * later passes see an ordinary first argument. */
static struct type *check_method_call(struct checker *c, struct node *n, struct sym *m, const struct type *st)
{
	struct node *callee = n->call.callee, *base = callee->field.base, *arg, *param;
	struct type *rt = m->decl->fn.recv->ty;
	size_t k = strlen(st->name);
	char *prefix = arena_alloc(c->a, k + 2);

	if (!m->decl->pub && m->decl->line >> LINE_SHIFT != c->mod)
		cerr(c, callee, E1097, "method %s.%s is private to its module; declare it pub fn there", st->name, m->name);
	check_recv_ro(c, n, base, m, st);
	if (!recv_reads(m) && rt->kind == TY_PTR && base->ty->kind != TY_PTR)
		addr_use(base); /* a &T method on a value: it may write that value */
	else if (!recv_reads(m))
		mut_use(base); /* a method that may write what base reaches */
	if (rt->kind == TY_PTR && base->ty->kind != TY_PTR) {
		check_recv_place(c, base, n, st, m, rt->ro);
		callee->field.base = wrap_unary(c, T_AMP, base, rt);
	} else if (rt->kind != TY_PTR && base->ty->kind == TY_PTR) {
		callee->field.base = wrap_unary(c, T_STAR, base, rt);
	}
	callee->sym = m;
	memcpy(prefix, st->name, k);
	prefix[k] = '.';
	for (arg = n->call.args, param = m->decl->fn.params; arg && param;
	     arg = arg->next, param = param->next)
		check_param_arg(c, arg, m->decl, param, prefix, m->name);
	if (arg || param)
		cerr(c, n, E1098, "wrong number of arguments to %s%s", prefix, m->name);
	return m->type;
}

/* The type of function fn as a value. */
static struct type *fn_type_of(struct checker *c, const struct node *fn)
{
	struct type *ps[64];
	const struct node *p;
	unsigned long long pmut = 0, pinto = 0, pkeep = 0;
	int k = 0;

	for (p = fn->fn.params; p; p = p->next) {
		if (k == 64)
			cerr(c, fn, E1099, "too many parameters for a function value");
		if (p->param.is_mut)
			pmut |= 1ull << k;
		if (p->param.is_into)
			pinto |= 1ull << k;
		if (p->param.is_keep)
			pkeep |= 1ull << k;
		ps[k++] = p->ty;
	}
	if (fn->fn.marks && fn->kind != N_CFN) /* its marks: it writes through its mut parameters, and has no context */
		return fn->fn.nowait ? type_fn_nowait(c->a, fn_marked(c, ps, k, fn->ty, pmut, pinto, pkeep, 0))
		                     : fn_marked(c, ps, k, fn->ty, pmut, pinto, pkeep, 0);
	return type_fn(c->a, ps, k, fn->ty); /* (a C function's: C's type, unmarked, whatever its G body says) */
}

/* type name isn't known; in a function literal, it may be a type parameter
 * of the generic function around it */
static _Noreturn void outer_type(struct checker *c, const struct node *at, const char *name)
{
	const char **o;

	for (o = c->fn && c->fn->fn.lit ? c->fn->fn.outer : NULL; o && *o; o++)
		if (strcmp(*o, name) == 0)
			cerr(c, at, E1100, "a function literal can't use the type parameters of the function around it ('%s'); "
			     "write a generic function instead", name);
	cerr(c, at, E1101, "unknown type '%s'", name);
}

/* name isn't declared; in a function literal, it may be a local of the
 * function around it, which a literal doesn't capture */
static _Noreturn void undefined(struct checker *c, const struct node *at, const char *name)
{
	const char **o;

	for (o = c->fn && c->fn->fn.lit ? c->fn->fn.outer : NULL; o && *o; o++)
		if (strcmp(*o, name) == 0)
			cerr(c, at, E1102, "a function literal captures nothing, and '%s' belongs to the function around it: "
			     "take it as the literal's first parameter and bind it, bind(fn(%s T, ...) { ... }, %s)",
			     name, name, name);
	if (strcmp(name, "id") == 0)
		cerr(c, at, E1103, "undefined: id (id[T] is a slab's handle type: a slab's add() makes one, there is no other)");
	if (strcmp(name, "keep") == 0)
		cerr(c, at, E1104, "undefined: keep (keep(x) is lift(x) since 0.18.0: the same copy one pool out)");
	{ /* habits from other languages: what G writes */
		static const struct { const char *name, *hint; } habit[] = {
			{ "nil", "G has no nil: an optional value is ?T and the empty one is none: p == none" },
			{ "null", "G has no null: an optional value is ?T and the empty one is none: p == none" },
			{ "NULL", "G has no NULL: an optional value is ?T and the empty one is none: p == none" },
			{ "len", "a length is a field: xs.len, s.len" },
			{ "args", "since 0.43.0 it is os.args(): import \"lib/os.gx\"" },
			{ "read_file", "since 0.43.0 it is io.read_file(path): import \"lib/io.gx\"" },
			{ "read_line", "since 0.43.0 it is io.read_line(): import \"lib/io.gx\"" },
		};
		size_t i;

		for (i = 0; i < sizeof habit / sizeof *habit; i++)
			if (strcmp(name, habit[i].name) == 0)
				cerr(c, at, E1105, "undefined: %s (%s)", name, habit[i].hint);
	}
	cerr(c, at, E1105, "undefined: %s%s", name, near_name(c, name));
}

/* The type of method m as a function: the receiver first. */
static struct type *method_type_of(struct checker *c, const struct node *fn)
{
	struct type *ps[64];
	const struct node *p;
	int k = 1;

	unsigned long long pmut = 0, pinto = 0, pkeep = 0;

	ps[0] = fn->fn.recv->ty;
	if (fn->fn.recv->param.is_keep)
		pkeep = 1; /* it keeps or returns its receiver */
	if (fn->fn.recv->param.is_mut)
		pmut = 1; /* it writes its receiver */
	if (fn->fn.recv->param.is_into)
		pinto = 1; /* it stores data it makes in its receiver */
	for (p = fn->fn.params; p; p = p->next) {
		if (k == 64)
			cerr(c, fn, E1099, "too many parameters for a function value");
		if (p->param.is_mut)
			pmut |= 1ull << k;
		if (p->param.is_into)
			pinto |= 1ull << k;
		if (p->param.is_keep)
			pkeep |= 1ull << k;
		ps[k++] = p->ty;
	}
	if (fn->fn.marks)
		return fn->fn.nowait ? type_fn_nowait(c->a, fn_marked(c, ps, k, fn->ty, pmut, pinto, pkeep, 0))
		                     : fn_marked(c, ps, k, fn->ty, pmut, pinto, pkeep, 0);
	return fn->fn.nowait ? type_fn_nowait(c->a, type_fn(c->a, ps, k, fn->ty)) : type_fn(c->a, ps, k, fn->ty);
}

static int has_field(const struct type *st, const char *name)
{
	const struct field *f;

	for (f = st->fields; f; f = f->next)
		if (strcmp(f->name, name) == 0)
			return 1;
	return 0;
}

/* bind(f, x): f's first parameter is x; a value of the function type of the
 * rest. f is a function's name (m, for a method value: its args are already
 * the method and the receiver, checked). */
static struct type *check_bind(struct checker *c, struct node *n, struct sym *m)
{
	struct node *f = n->call.args, *x;
	struct type *ft, *ps[64];
	struct sym *y;
	int i;

	if (!f || !(x = f->next) || x->next)
		cerr(c, n, E1106, "bind takes a function and the value of its first parameter: bind(f, x)");
	if (m) {
		y = m;
		ft = f->ty;
	} else {
		c->binding++;
		ft = check_expr(c, f, NULL);
		c->binding--;
		y = f->sym;
		if (f->kind != N_IDENT || !y || y->kind != SYM_FN)
			cerr(c, f, E1107, "bind's first argument is the name of a function, not a %s value; "
			     "bind(f, x) fixes f's first parameter", ft->kind == TY_FN ? "function" : ft->name);
		if (!ft->nparams)
			cerr(c, f, E1108, "%s takes no parameters, so there is nothing to bind", y->name);
		{ /* not &a[i]: the value keeps it; a read-only first parameter takes a read-only x */
			const struct node *saved = c->path_base;
			int ro = 0;
			struct type *pt = y->decl->fn.params && !mkmuted("bind") ? marks_view(c, y->decl, y->decl->fn.params, &ro)
			                                                           : ft->params[0];

			const struct node *saved_ro = c->ro_arg;

			if (ro)
				c->path_base = x;
			if (ro || constify(c, pt) == pt)
				c->ro_arg = x;
			check_arg(c, x, pt, "", "bind");
			c->path_base = saved;
			c->ro_arg = saved_ro;
		}
	}
	for (i = 1; i < ft->nparams; i++)
		ps[i - 1] = ft->params[i];
	y->bound = 1;
	y->decl->fn.bound = 1;
	{
		struct type *bt;

		if (ft->marked) /* what f writes through its first parameter, it writes through what it is bound to */
			bt = fn_marked(c, ps, ft->nparams - 1, ft->elem, ft->pmut >> 1, ft->pinto >> 1, ft->pkeep >> 1,
			               ft->pinto & 1 ? 2 : (int)(ft->pmut & 1));
		else
			bt = type_fn(c->a, ps, ft->nparams - 1, ft->elem);
		return ft->nowait ? type_fn_nowait(c->a, bt) : bt; /* bound, a nowait function still never waits */
	}
}

/* x.m as a value: bind(m, x), the receiver passed the way m declares it
 * (as in check_method_call: &x for a &T method on a T, *p for a T method
 * on a pointer). n becomes that call. */
static struct type *check_method_value(struct checker *c, struct node *n, struct sym *m, const struct type *st)
{
	struct node *base = n->field.base, *f, *callee;
	struct type *rt = m->decl->fn.recv->ty;

	if (!m->decl->pub && m->decl->line >> LINE_SHIFT != c->mod)
		cerr(c, n, E1097, "method %s.%s is private to its module; declare it pub fn there", st->name, m->name);
	check_recv_ro(c, n, base, m, st);
	if (!recv_reads(m))
		mut_use(base);
	if (rt->kind == TY_PTR && base->ty->kind != TY_PTR) {
		check_recv_place(c, base, n, st, m, rt->ro);
		base = wrap_unary(c, T_AMP, base, rt);
	} else if (rt->kind != TY_PTR && base->ty->kind == TY_PTR) {
		base = wrap_unary(c, T_STAR, base, rt);
	}
	f = node_new(c->a, N_IDENT, n->line, n->col);
	f->ident.name = m->name;
	f->sym = m;
	f->ty = method_type_of(c, m->decl);
	callee = node_new(c->a, N_IDENT, n->line, n->col);
	callee->ident.name = "bind";
	callee->sym = lookup(c, "bind");
	base->next = NULL;
	f->next = base;
	n->kind = N_CALL;
	n->call.callee = callee;
	n->call.args = f;
	return check_bind(c, n, m);
}

/* ---- interfaces ----
 * interface I { fn m(params) R }: a &T fits I when T has a method m (on T
 * or &T) of that type for each of I's, visible where the conversion is. A
 * value of I is {&T, T's table}: conversions record (T, I) for the emitter
 * and mark T's methods bound (calls through I are checked against every
 * bound method of their type, as calls through function values are). */
static struct checker *the_checker; /* fits() is context-free otherwise */
static struct ifimpl *ifimpls;
static struct type **ifaces;
static int nifaces, cifaces;

const struct ifimpl *check_ifimpls(void)
{
	return ifimpls;
}

struct type *const *check_ifaces(int *n)
{
	*n = nifaces;
	return ifaces;
}

static const struct field *iface_method(const struct type *it, const char *name)
{
	const struct field *f;

	for (f = it->fields; f; f = f->next)
		if (strcmp(f->name, name) == 0)
			return f;
	return NULL;
}

/* append to buf (size n, length *k) what snprintf makes of fmt, cut to fit:
 * snprintf returns the length it wanted, which can pass n */
static void iface_cat(char *buf, size_t n, size_t *k, const char *fmt, const char *a, const char *b)
{
	int w;

	if (*k >= n - 1)
		return;
	w = snprintf(buf + *k, n - *k, fmt, a, b);
	if (w > 0)
		*k += (size_t)w < n - *k ? (size_t)w : n - 1 - *k;
}

/* "write(s string) !, flush() !": what I asks for, for messages */
static const char *iface_list(struct checker *c, const struct type *it)
{
	char buf[512];
	size_t k = 0;
	const struct field *f;
	const struct type *r;
	int i;

	buf[0] = 0;
	for (f = it->fields; f; f = f->next) {
		iface_cat(buf, sizeof buf, &k, "%s%s(", f == it->fields ? "" : ", ", f->name);
		for (i = 0; i < f->type->nparams; i++)
			iface_cat(buf, sizeof buf, &k, "%s%s", i ? ", " : "", f->type->params[i]->name);
		r = f->type->elem;
		iface_cat(buf, sizeof buf, &k, ")%s%s", r == &ty_void ? "" : " ",
		          r == &ty_void ? "" : r->kind == TY_RESULT && r->elem == &ty_void ? "!" : r->name);
	}
	return arena_strndup(c->a, buf, k);
}

static const char *afmt(struct checker *c, const char *fmt, const char *a, const char *b)
{
	char buf[512];
	int k = snprintf(buf, sizeof buf, fmt, a, b);

	return arena_strndup(c->a, buf, k < 0 ? 0 : (size_t)k < sizeof buf ? (size_t)k : sizeof buf - 1);
}

/* the mark the last interface method iface_fits refused for lacks: mark
 * (NULL: it was something else) on its receiver, or on the parameters in
 * bits */
static struct {
	const struct field *f;
	const char *mark;
	unsigned long long bits;
	int recv;
} iface_miss;

static void iface_missing(const struct field *f, const char *mark, int recv, unsigned long long bits)
{
	iface_miss.f = f;
	iface_miss.mark = mark;
	iface_miss.recv = recv;
	iface_miss.bits = bits;
}

/* Does a &t fit interface it? If not, *why (when why isn't NULL) says why. */
static int iface_fits(const struct type *t, const struct type *it, const char **why)
{
	struct checker *c = the_checker;
	const struct field *f;
	int i;

	iface_miss.mark = NULL;
	if (t->kind == TY_PARAM) {
		if (t->iface == it)
			return 1;
		if (why)
			*why = t->iface ? afmt(c, "its constraint is %s, not %s", t->iface->name, it->name)
			                : "it has no constraint naming that interface";
		return 0;
	}
	if (t->kind != TY_STRUCT && t->kind != TY_ENUM) {
		if (why)
			*why = afmt(c, "%s has no methods%s", t->name, "");
		return 0;
	}
	for (f = it->fields; f; f = f->next) {
		struct sym *y = find_method(c, t, f->name);
		struct type *mt;

		if (!y) {
			if (why)
				*why = afmt(c, "it has no method %s (%s asks for it)", f->name, it->name);
			return 0;
		}
		if (!y->decl->pub && y->decl->line >> LINE_SHIFT != c->mod) {
			if (why)
				*why = afmt(c, "its method %s is private to its module%s", f->name, "");
			return 0;
		}
		mt = method_type_of(c, y->decl);
		for (i = 0; i < f->type->nparams && i + 1 < mt->nparams && mt->params[i + 1] == f->type->params[i]; i++) {
		}
		if (i < f->type->nparams || mt->nparams != f->type->nparams + 1 || mt->elem != f->type->elem) {
			if (why) {
				struct type *rest = type_fn(c->a, mt->params + 1, mt->nparams - 1, mt->elem);

				*why = afmt(c, afmt(c, "its method %%s is %s, %s asks for ", rest->name, it->name), f->name, "");
				*why = afmt(c, "%s%s", *why, f->type->name);
			}
			return 0;
		}
		if (f->type->nowait && !mt->nowait && !mkmuted("nowaitfit")) { /* it promises it */
			if (why)
				*why = afmt(c, afmt(c, "its method %s isn't nowait, which %s's %%s promises (declare it nowait fn)",
				                       f->name, it->name), f->name, "");
			return 0;
		}
		if (!mkmuted("ifacefit")) { /* its writes within the interface's: receiver, then parameters */
			int rw = mt->marked ? (int)(mt->pmut & 1) : !recv_reads(y);
			unsigned long long rel = f->type->marked ? f->type->prel : ~0ull;
			unsigned long long mp = mt->marked ? mt->pmut >> 1 : rel, fp = f->type->marked ? f->type->pmut : rel;

			if (rw && !writes_ctx(f->type)) {
				iface_missing(f, "mut", 1, 0);
				if (why)
					*why = afmt(c, afmt(c, "its method %s writes its receiver, which %s's %%s doesn't allow (declare "
					                       "it fn (mut) %%s there to allow that)", f->name, it->name),
					            f->name, f->name);
				return 0;
			}
			if (mp & ~fp & rel) {
				iface_missing(f, "mut", 0, mp & ~fp & rel);
				if (why)
					*why = afmt(c, afmt(c, "its method %s writes through a parameter %s's %%s doesn't mark mut",
					                       f->name, it->name), f->name, "");
				return 0;
			}
			if (!mkmuted("intofit")) { /* and stores what it makes within the interface's (stage D) */
				int ri = mt->marked ? (int)(mt->pinto & 1) : !recv_reads(y);
				unsigned long long mi = mt->marked ? mt->pinto >> 1 : rel, fi = f->type->marked ? f->type->pinto : rel;

				if (ri && !into_ctx(f->type)) {
					iface_missing(f, "into", 1, 0);
					if (why)
						*why = afmt(c, afmt(c, "its method %s stores data it makes in its receiver, which %s's "
						                       "%%s doesn't allow (declare it fn (into) %%s there to allow that)",
						                       f->name, it->name), f->name, f->name);
					return 0;
				}
				if (mi & ~fi & rel) {
					iface_missing(f, "into", 0, mi & ~fi & rel);
					if (why)
						*why = afmt(c, afmt(c, "its method %s stores data it makes through a parameter %s's %%s "
						                       "doesn't mark into", f->name, it->name), f->name, "");
					return 0;
				}
			}
			if (!mkmuted("keepfit")) { /* and keeps only what the interface's says (its receiver: as today) */
				unsigned long long krel = keep_rel(f->type->params, f->type->nparams);
				unsigned long long mk = mt->marked ? mt->pkeep >> 1 : krel, fk = f->type->marked ? f->type->pkeep : krel;

				if (mk & ~fk & krel) {
					iface_missing(f, "keep", 0, mk & ~fk & krel);
					if (why)
						*why = afmt(c, afmt(c, "its method %s keeps or returns a parameter %s's %%s doesn't mark "
						                       "keep", f->name, it->name), f->name, "");
					return 0;
				}
			}
		}
	}
	return 1;
}

/* The C size of a value of t made only of numbers, bools and slab handles
 * (structs of them, with C's alignment), or -1: what an interface value
 * can hold inside it (*align: its alignment). No pointers, strings or
 * slices: a value held inside refers to no arena. */
static int plain_size(const struct type *t, int *align)
{
	const struct field *f;
	int size = 0, a, k, max = 1;

	switch (t->kind) {
	case TY_INT: case TY_FLOAT:
		return *align = t->bits / 8;
	case TY_BOOL:
		return *align = 1;
	case TY_ID:
		return *align = 8;
	case TY_STRUCT:
		for (f = t->fields; f; f = f->next) {
			if ((k = plain_size(f->type, &a)) < 0)
				return -1;
			size = (size + a - 1) / a * a + k;
			if (a > max)
				max = a;
		}
		*align = max;
		return (size + max - 1) / max * max;
	default:
		return -1; /* strings, slices, maps (arena data), options, enums, ... */
	}
}

/* Does a t (not a pointer) fit interface it, copied into the value? Each
 * method it asks for is declared on t itself (so a copy is never
 * observed), and t is at most two words of plain data. */
static int iface_byval(const struct type *t, const struct type *it, const char **why)
{
	struct checker *c = the_checker;
	const struct field *f;
	int a;

	if (!iface_fits(t, it, why))
		return 0;
	for (f = it->fields; f; f = f->next)
		if (find_method(c, t, f->name)->decl->fn.recv->ty->kind == TY_PTR) {
			if (why)
				*why = afmt(c, "its method %s takes &%s: pass a pointer to it (&x, with x declared mut), "
				            "which the method can change", f->name, t->name);
			return 0;
		}
	if (plain_size(t, &a) < 0 || plain_size(t, &a) > 16) {
		if (why)
			*why = afmt(c, "a %s is held inside an interface value only if it is at most two words of numbers "
			            "and bools; pass a pointer to it (&x)%s", t->name, "");
		return 0;
	}
	return 1;
}

/* Does a const &t fit interface it? Each method it asks for takes a const
 * &t, or a t that has nothing a copy could be written through. */
static int iface_ro(const struct type *t, const struct type *it, const char **why)
{
	struct checker *c = the_checker;
	const struct field *f;

	if (!iface_fits(t, it, why))
		return 0;
	if (t->kind == TY_PARAM)
		return 1;
	for (f = it->fields; f; f = f->next) {
		const struct sym *m = find_method(c, t, f->name);
		const struct type *rt = m->decl->fn.recv->ty;

		if (recv_reads(m))
			continue;
		if (rt->kind == TY_PTR && !rt->ro) {
			if (why)
				*why = afmt(c, "its method %s takes &%s, which can change it (a method that only reads takes it without mut)", f->name, t->name);
			return 0;
		}
		if (rt->kind != TY_PTR && constify(c, (struct type *)t) != t) {
			if (why)
				*why = afmt(c, "its method %s takes %s by value, and a copy could be written through (give it a &T receiver, read-only without mut)", f->name, t->name);
			return 0;
		}
	}
	return 1;
}

/* t (byval) or &t becomes interface it here: its table is needed, its
 * methods bound */
static void iface_use(struct checker *c, struct type *t, struct type *it, int byval)
{
	struct ifimpl *m;
	const struct field *f;
	int i = 0, n = 0;

	if (t->param)
		return;
	for (m = ifimpls; m; m = m->next)
		if (m->t == t && m->iface == it && m->byval == byval)
			return;
	for (f = it->fields; f; f = f->next)
		n++;
	m = ARENA_NEW(c->a, struct ifimpl);
	m->t = t;
	m->iface = it;
	m->byval = byval;
	m->ms = arena_alloc(c->a, (size_t)n * sizeof *m->ms);
	for (f = it->fields; f; f = f->next, i++) {
		m->ms[i] = find_method(c, t, f->name);
		m->ms[i]->bound = 1;
		m->ms[i]->decl->fn.bound = 1;
	}
	m->next = ifimpls;
	ifimpls = m;
}

/* Before E1110 or E1111 about t (a pointer's element, or a value) and it:
 * the notes at the interface's method for the marks it lacks. 0 if no mark
 * is the reason. */
static int iface_notes(const struct type *t, const struct type *it)
{
	const struct node *p;
	int i = 0;

	if (iface_fits(t, it, NULL) || !iface_miss.mark || !iface_miss.f->decl)
		return 0;
	if (iface_miss.recv) {
		cnote(iface_miss.f->decl, "interface method '%s' doesn't allow %s its receiver: declare it `fn (%s) %s` "
		      "if a type that fits may (gx fix writes it)", iface_miss.f->name,
		      strcmp(iface_miss.mark, "mut") == 0 ? "writing" : "storing in", iface_miss.mark, iface_miss.f->name);
		return 1;
	}
	for (p = iface_miss.f->decl->fn.params; p && i < 64; p = p->next, i++)
		if (iface_miss.bits >> i & 1)
			cnote(p, "'%s' isn't %s, in interface method %s: declare it so if a type that fits may need it "
			      "(gx fix writes it)", p->param.name, iface_miss.mark, iface_miss.f->name);
	return 1;
}

/* t doesn't fit want: if want is an interface, why (else nothing) */
static void iface_hint(struct checker *c, const struct node *at, const struct type *t, const struct type *want)
{
	const char *why;
	const struct type *it = want->kind == TY_IFACE ? want :
	                        want->kind == TY_OPTION && want->elem->kind == TY_IFACE ? want->elem : NULL;
	const struct type *tp = is_ptropt(t) ? t->elem : t, *wp = is_ptropt(want) ? want->elem : want;

	if (tp->kind == TY_PTR && tp->ro && wp->kind == TY_PTR && !wp->ro && tp->elem == wp->elem)
		marks_note(c, at), cerr(c, at, E1109, "cannot use %s as %s: what is read-only can't be given where it may be written", t->name, want->name);
	if (!it)
		return;
	if (tp->kind == TY_PTR || tp->kind == TY_STRUCT || tp->kind == TY_ENUM) {
		const struct field *f;

		for (f = it->fields; f; f = f->next)
			check_failed_method(c, tp->kind == TY_PTR ? tp->elem : tp, f->name);
	}
	if (t->kind == TY_PTR && t->ro && !iface_ro(t->elem, it, &why)) {
		if (!iface_notes(t->elem, it))
			marks_note(c, at);
		cerr(c, at, E1110, "%s doesn't fit %s: %s", t->name, it->name, why);
	}
	if (t->kind == TY_PTR && !iface_fits(t->elem, it, &why)) {
		iface_notes(t->elem, it);
		cerr(c, at, E1110, "%s doesn't fit %s: %s", t->name, it->name, why);
	}
	if ((t->kind == TY_STRUCT || t->kind == TY_ENUM) && !iface_byval(t, it, &why))
		iface_notes(t, it), cerr(c, at, E1111, "%s can't become %s by value: %s", t->name, it->name, why);
	if (t->kind == TY_IFACE)
		cerr(c, at, E1112, "cannot use %s as %s: an interface value converts to no other interface", t->name, it->name);
}

/* [W: Writer]: the interface a constraint names, or NULL */
static struct type *lookup_type_quiet(struct checker *c, const struct node *n)
{
	const struct sym *y = n->ident.mod ? NULL : lookup(c, n->ident.name);

	if (!n->ident.mod && (!y || y->kind != SYM_TYPE))
		return NULL;
	return resolve_type(c, n);
}

/* Pass 0: interface I { ... }: its name, then (once types are known) its
 * methods' types */
static void declare_iface(struct checker *c, struct node *n)
{
	n->ty = module_type(c, n->enum_.name);
	n->ty->kind = TY_IFACE;
	n->sym = declare(c, n, SYM_TYPE, n->enum_.name, n->ty, n);
	if (nifaces == cifaces) {
		struct type **a;

		cifaces = cifaces ? cifaces * 2 : 16;
		a = arena_alloc(c->a, (size_t)cifaces * sizeof *a);
		if (nifaces)
			memcpy(a, ifaces, (size_t)nifaces * sizeof *a);
		ifaces = a;
	}
	ifaces[nifaces++] = n->ty;
}

static void resolve_iface(struct checker *c, struct node *n)
{
	struct node *m, *q, *p;
	struct field **tail = &n->ty->fields;

	for (m = n->enum_.variants; m; m = m->next) {
		struct type *ps[64];
		struct field *fd;
		int k = 0;

		for (q = n->enum_.variants; q != m; q = q->next)
			if (strcmp(q->fn.name, m->fn.name) == 0)
				cerr(c, m, E1113, "interface %s names method %s twice", n->enum_.name, m->fn.name);
		for (p = m->fn.params; p; p = p->next) {
			if (k == 64)
				cerr(c, p, E1114, "too many parameters");
			p->ty = ps[k++] = resolve_value_type(c, p->param.type);
		}
		m->ty = m->fn.ret ? resolve_ret_type(c, m->fn.ret) : &ty_void;
		fd = ARENA_NEW(c->a, struct field);
		fd->name = m->fn.name;
		fd->decl = m;
		{ /* fn (mut) m(...): it writes its receiver; mut parameters it writes through */
			unsigned long long pmut = 0, pinto = 0, pkeep = 0;
			int i = 0;

			for (p = m->fn.params; p; p = p->next, i++) {
				if (p->param.is_mut && i < 64)
					pmut |= 1ull << i;
				if (p->param.is_into && i < 64)
					pinto |= 1ull << i;
				if (p->param.is_keep && i < 64)
					pkeep |= 1ull << i;
			}
			fd->type = fn_marked(c, ps, k, m->ty, pmut, pinto, pkeep, m->fn.wctx);
			if (m->fn.nowait) /* nowait fn m(): its implementations promise it, and a call through it doesn't wait */
				fd->type = type_fn_nowait(c->a, fd->type);
		}
		*tail = fd;
		tail = &fd->next;
	}
}

/* f(args) where f is a value of function type ft (callee->ty is set). */
static struct type *check_indirect(struct checker *c, struct node *n, struct type *ft)
{
	struct node *arg = n->call.args;
	int i;

	for (i = 0; i < ft->nparams && arg; i++, arg = arg->next) {
		struct type *pt = ft->params[i];
		const struct node *saved = c->path_base, *saved_ro = c->ro_arg;
		struct type *k;

		/* a parameter the type doesn't mark mut: a reader, given a read-only value */
		if (ft->marked && i < 64 && !(ft->pmut >> i & 1) && !marks_exempt(pt) && !mkmuted("varg")) {
			if ((k = constify(c, pt)))
				pt = k;
			else
				c->path_base = arg;
			c->ro_arg = arg;
		}
		check_call_arg(c, arg, pt, "", "a function value");
		c->path_base = saved;
		c->ro_arg = saved_ro;
	}
	if (i < ft->nparams || arg)
		cerr(c, n, E1115, "wrong number of arguments: %s takes %d", ft->name, ft->nparams);
	return ft->elem;
}

/* xs.sort() (numbers, strings) or xs.sort(less), less fn(T, T) bool: in place, stable */
/* l.pop() ?T, l.insert(i, v), l.clear(), l.take() []T: on *l (t: its []T) */
static struct type *check_list_method(struct checker *c, struct node *n, struct type *t)
{
	struct node *callee = n->call.callee;
	const char *m = callee->field.name;
	int nargs = 0;
	struct node *x;

	for (x = n->call.args; x; x = x->next)
		nargs++;
	if (nargs != (m[0] == 'i' ? 2 : 0))
		cerr(c, n, m[0] == 'i' ? E1116 : E1117,
		     m[0] == 'i' ? "insert takes two arguments: insert(i, v)" : "%s() takes no arguments", m);
	check_assignable(c, callee->field.base, n, 0);
	if (m[0] == 'i') {
		check_arg(c, n->call.args, &ty_int, "", "insert");
		check_arg(c, n->call.args->next, t->elem, "", "insert");
		return &ty_void;
	}
	if (m[0] == 'p')
		return type_option(c->a, t->elem);
	if (m[0] == 't')
		return t; /* its elements, as a view of their own; l is left empty */
	return &ty_void;
}

static struct type *check_sort(struct checker *c, struct node *n, struct type *t)
{
	struct type *ps[2], *lt;

	ps[0] = ps[1] = t->elem;
	lt = type_fn(c->a, ps, 2, &ty_bool);
	if (n->call.args && n->call.args->next)
		cerr(c, n, E1118, "sort takes at most one argument (a less function); got %d", nargs_of(n));
	if (n->call.args) {
		check_arg(c, n->call.args, lt, "", "sort");
		t->sort |= 1;
	} else {
		if (!is_ordered(t->elem))
			cerr(c, n, E1119, "%s has no natural order; give sort a less function: xs.sort(less) "
			     "with fn less(a %s, b %s) bool", t->name, t->elem->name, t->elem->name);
		t->sort |= 3;
	}
	check_assignable(c, n->call.callee->field.base, n, 0);
	return &ty_void;
}

static struct type *check_zero(struct checker *c, struct node *n);

static struct type *check_call(struct checker *c, struct node *n)
{
	struct node *callee = n->call.callee, *arg, *param;
	struct sym *y;

	if (callee->kind == N_TOPT)
		return check_optconv(c, n);
	if (callee->kind == N_TCHAN) { /* chan[T](cap) */
		struct type *t = resolve_type(c, callee);

		if (!n->call.args || n->call.args->next)
			cerr(c, n, E1120, "chan[T](cap) takes the capacity (0: unbuffered); got %d", nargs_of(n));
		check_arg(c, n->call.args, &ty_int, "", "chan");
		uses_tasks = 1;
		return t;
	}
	if (callee->kind == N_INDEX && targs_by_index(c, callee))
		callee = n->call.callee; /* the node now is f, with its type argument */
	if (callee->kind == N_IDENT && !is_c_ref(callee) && !callee->ident.targs &&
	    strcmp(callee->ident.name, "list") == 0 && !lookup(c, "list")) { /* list(xs): a new list of xs's elements */
		struct type *t;

		if (!n->call.args || n->call.args->next)
			cerr(c, n, E1121, "list(xs) takes one slice: a new list of its elements");
		t = check_expr(c, n->call.args, NULL);
		if (is_list_t(t)) {
			coerce(c, n->call.args, t->ro ? type_cslice(c->a, t->elem->elem) : t->elem);
			t = n->call.args->ty;
		}
		if (t->kind != TY_SLICE)
			cerr(c, n->call.args, E1122, "list(xs) takes a slice, not %s", t->name);
		/* written xs.list() from here on: a built-in method of the slice (receiver first, as push's) */
		callee = node_new(c->a, N_FIELD, n->call.callee->line, n->call.callee->col);
		callee->field.base = n->call.args;
		callee->field.name = "list";
		n->call.callee = callee;
		n->call.args = NULL;
		return type_list(c->a, t->elem);
	}
	if (callee->kind == N_IDENT && !is_c_ref(callee)) {
		y = lookup(c, callee->ident.name);
		check_poison(c, y);
		if (!y)
			undefined(c, callee, callee->ident.name);
		callee->sym = y;
		if (y->kind == SYM_TYPE)
			return check_conversion(c, n, y->type);
		if (callee->ident.targs && !(y->kind == SYM_FN && y->gen) &&
		    !(y->kind == SYM_BUILTIN && (strcmp(y->name, "cell") == 0 || strcmp(y->name, "slab") == 0)))
			cerr(c, callee, E1021, "%s is not generic: it takes no type arguments", y->name);
		if (y->kind == SYM_BUILTIN)
			return check_builtin(c, n, y);
		if (y->kind == SYM_VAR && y->type->kind == TY_FN) {
			struct type *ft;
			const struct node *saved = c->path_base;

			c->path_base = callee; /* called, not read out whole */
			ft = check_expr(c, callee, NULL);
			c->path_base = saved;
			check_call_ro(c, callee, callee, "a function value", ft);
			return res_view(c, n, check_indirect(c, n, ft), NULL);
		}
		if (y->kind != SYM_FN)
			cerr(c, callee, E1123, "%s is not a function", y->name);
		if (y->gen)
			return res_view(c, n, check_generic_call(c, n, y), NULL);
		for (arg = n->call.args, param = y->decl->fn.params; arg && param;
		     arg = arg->next, param = param->next)
			check_param_arg(c, arg, y->decl, param, "", y->name);
		if (arg || param)
			cerr(c, n, E1124, "wrong number of arguments to %s", y->name);
		return res_view(c, n, y->type, NULL);
	}
	if (callee->kind == N_FIELD && (y = qualified(c, callee))) { /* m.f(...), m.T(x) */
		check_poison(c, y);
		callee->sym = y;
		if (y->kind == SYM_TYPE)
			return check_conversion(c, n, y->type);
		if (y->kind != SYM_FN)
			cerr(c, callee, E1125, "%s.%s is not a function", callee->field.base->ident.name, y->name);
		if (callee->field.targs && !y->gen)
			cerr(c, callee, E1021, "%s is not generic: it takes no type arguments", y->name);
		if (y->gen)
			return res_view(c, n, check_generic_call(c, n, y), NULL);
		for (arg = n->call.args, param = y->decl->fn.params; arg && param;
		     arg = arg->next, param = param->next)
			check_param_arg(c, arg, y->decl, param, "", y->name);
		if (arg || param)
			cerr(c, n, E1124, "wrong number of arguments to %s", y->name);
		return res_view(c, n, y->type, NULL);
	}
	if (callee->kind == N_FIELD && is_c_ref(callee->field.base)) {
		struct type *cp = char_ptr(c);

		y = find_cfn(c, callee->field.name);
		if (!y)
			cerr(c, callee, E1126, "undeclared C function C.%s; declare it with fn C.%s(...)",
			     callee->field.name, callee->field.name);
		if (y->kind == SYM_CCONST)
			cerr(c, callee, E1127, "C.%s is a constant, not a function", callee->field.name);
		callee->sym = y;
		for (arg = n->call.args, param = y->decl->fn.params; arg && param;
		     arg = arg->next, param = param->next) {
			if (arg->kind == N_STR && param->ty == cp)
				arg->ty = cp; /* string literal -> &C.char */
			else
				check_call_arg(c, arg, param->ty, "C.", y->name);
		}
		if (param)
			cerr(c, n, E1128, "not enough arguments to C.%s", y->name);
		if (arg && !y->decl->fn.variadic)
			cerr(c, arg, E1129, "too many arguments to C.%s", y->name);
		for (; arg; arg = arg->next) {
			struct type *t;

			if (arg->kind == N_STR) {
				arg->ty = cp;
				continue;
			}
			t = check_expr(c, arg, NULL);
			if (t == &ty_string)
				cerr(c, arg, E1130, "cannot pass string to the variadic part of C.%s; use .cstr()", y->name);
			if (t->kind != TY_INT && t->kind != TY_FLOAT && t->kind != TY_BOOL && t->kind != TY_PTR && !is_ptropt(t))
				cerr(c, arg, E1131, "cannot pass %s to the variadic part of C.%s", t->name, y->name);
			if (t == &ty_int && !is_lit(arg)) /* a literal is written as a C int */
				cwarn(arg, W1002, "an int is 64-bit: C.%s's variadic part reads %%d as 32 (pass i32(x), or use %%ld)",
				      y->name);
		}
		return y->type;
	}
	if (callee->kind == N_FIELD && callee->field.base->kind == N_ALIT && callee->field.base->alit.bare)
		return check_zero(c, n);
	if (callee->kind == N_FIELD) { /* method call; callee->sym stays NULL for built-in methods */
		struct type *t = check_base(c, callee->field.base), *st;

		if (t->kind == TY_PTR && t->list) { /* l.m(...): a slice method, or a list's, on *l */
			int ro = t->ro;

			t = t->elem;
			callee->field.base = wrap_unary(c, T_STAR, callee->field.base, t);
			callee->field.base->roplace = ro;
		} else if (t->kind == TY_PTR && t->elem->kind == TY_SLICE &&
		    (strcmp(callee->field.name, "push") == 0 || strcmp(callee->field.name, "extend") == 0)) {
			t = t->elem; /* p.push(x) on a &[]T pushes onto *p */
			callee->field.base = wrap_unary(c, T_STAR, callee->field.base, t);
		}
		if (strcmp(callee->field.name, "clone") == 0 && t->kind != TY_SLICE && callee->field.base->copy &&
		    !find_method(c, t, "clone")) { /* m[k].clone(): the copy out of an owner, asked for */
			struct node *base = callee->field.base, *next = n->next;

			if (n->call.args)
				cerr(c, n, E1132, "clone() takes no arguments; got %d", nargs_of(n));
			*n = *base; /* the read itself, copying where it ends (the path up to it is read in place) */
			n->next = next;
			n->cloned = 1;
			return n->ty;
		}
		check_builtin_ro(c, callee, t);
		if (t->kind == TY_SLICE && is_list_m(callee->field.name)) {
			if (!list_place(callee->field.base))
				cerr(c, callee, E1133, "%s is a view and can't %s; take a list[%s]", t->name,
				     strcmp(callee->field.name, "take") == 0 ? "be taken" : "change length", t->elem->name);
			return check_list_method(c, n, t);
		}
		if (t->kind == TY_SLICE && c->fn && !list_place(callee->field.base) &&
		    !mkmuted("listgrow") &&
		    (strcmp(callee->field.name, "push") == 0 || strcmp(callee->field.name, "extend") == 0)) {
			grow_note(c, callee->field.base, t);
			cerr(c, callee, E1134, "%s() onto %s: a slice is a view of its elements and can't grow; what "
			     "grows is a list[%s], which its copies share", callee->field.name, t->name, t->elem->name);
		}
		if (t->kind == TY_SLICE && t->ro &&
		    (strcmp(callee->field.name, "sort") == 0 || strcmp(callee->field.name, "push") == 0 ||
		     strcmp(callee->field.name, "extend") == 0 || strcmp(callee->field.name, "cptr") == 0))
			marks_note(c, callee->field.base),
			cerr(c, callee, E1135, "%s() would change %s%s; copy it with .clone() first", callee->field.name,
			     t->name, rosfx(t));
		if (t->kind == TY_SLICE && strcmp(callee->field.name, "clone") == 0) { /* a writable copy */
			if (n->call.args)
				cerr(c, n, E1132, "clone() takes no arguments");
			return type_slice(c->a, t->elem);
		}
		if (t->kind == TY_SLICE && strcmp(callee->field.name, "sort") == 0)
			return check_sort(c, n, t);
		if (t->kind == TY_SLICE && strcmp(callee->field.name, "cptr") == 0) {
			if (n->call.args)
				cerr(c, n, E1136, "cptr() takes no arguments; got %d", nargs_of(n));
			if (t->elem == &ty_u8)
				return char_ptr(c); /* a buffer for C to fill: &C.char to the first byte */
			if (t->elem->kind != TY_INT && t->elem->kind != TY_FLOAT)
				cerr(c, callee, E1137, "cptr() needs a slice of numbers, not %s%s", t->name,
				     t->elem->kind == TY_STRUCT ? " (a struct's C layout isn't promised)" : "");
			return type_ptr(c->a, t->elem); /* &T to the first element */
		}
		if (t->kind == TY_SLICE && t->elem == &ty_string && strcmp(callee->field.name, "join") == 0) { /* const too */
			if (!n->call.args || n->call.args->next)
				cerr(c, n, E1138, "join takes exactly one argument (the separator); got %d", nargs_of(n));
			check_arg(c, n->call.args, &ty_string, "", "join");
			return &ty_string;
		}
		if (t->kind == TY_SLICE && strcmp(callee->field.name, "extend") == 0) { /* xs.extend(ys); []u8: a string too */
			struct type *at;

			if (!n->call.args || n->call.args->next)
				cerr(c, n, E1139, "extend takes exactly one argument; got %d", nargs_of(n));
			at = check_expr(c, n->call.args, t);
			if (at != t && !(t->elem == &ty_u8 && at == &ty_string) && !fits(at, type_cslice(c->a, t->elem)))
				cerr(c, n->call.args, E1140, "cannot extend %s with %s%s", t->name, at->name,
				     t->elem == &ty_u8 ? " (a []u8 takes a []u8 or a string)" : "");
			if (is_list_t(at)) /* l.extend(other): other's elements, as a view */
				coerce(c, n->call.args, type_cslice(c->a, t->elem));
			check_assignable(c, callee->field.base, n, 0);
			return &ty_void;
		}
		if (t->kind == TY_SLICE && strcmp(callee->field.name, "push") == 0) {
			if (!n->call.args || n->call.args->next)
				cerr(c, n, E1141, "push takes exactly one argument; got %d", nargs_of(n));
			check_arg(c, n->call.args, t->elem, "", "push");
			check_assignable(c, callee->field.base, n, 0);
			return &ty_void;
		}

		if (t->kind == TY_SLICE && strcmp(callee->field.name, "get") == 0) { /* xs.get(i) ?T: none out of range */
			struct type *et = t->elem;

			if (!n->call.args || n->call.args->next)
				cerr(c, n, E1142, "get takes one argument, a position: xs.get(i); got %d", nargs_of(n));
			check_index(c, n->call.args);
			if (ro_base(callee->field.base) || t->ro) /* as xs[i] */
				et = roread(c, n, et);
			type_option(c->a, t->elem); /* the helper's (emit_slice_ops), beside pop's */
			{ /* as written (decl_type): returned, it is what it was given, as xs[i] is (item 2) */
				struct type *dt = decl_type(callee->field.base, 0);

				if (dt && dt->kind == TY_SLICE && !dt->ro)
					n->wty = type_option(c->a, dt->elem);
			}
			return type_option(c->a, et);
		}
		if (t == &ty_string) {
			struct type *r = check_str_method(c, n);

			if (r)
				return r;
		}
		if (t->kind == TY_MAP)
			return check_map_method(c, n, t);
		if (t->kind == TY_CHAN)
			return check_chan_method(c, n, t);
		if (t == &ty_decimal)
			return check_dec_method(c, n);
		if (t->kind == TY_IFACE || (t->kind == TY_OPTION && t->elem->kind == TY_IFACE) ||
		    (t->kind == TY_PTR && t->elem->kind == TY_PARAM && t->elem->iface)) { /* through its table */
			const struct type *it = t->kind == TY_PTR ? t->elem->iface : t->kind == TY_OPTION ? t->elem : t;
			const struct field *f = iface_method(it, callee->field.name);

			if (t->kind == TY_OPTION)
				cerr(c, callee, E1143, "%s may be none; unwrap it with or { } first", t->name);
			if (!f)
				cerr(c, callee, E1144, "%s has no method '%s' (%s)", t->kind == TY_PTR ? t->elem->name : it->name,
				     callee->field.name, iface_list(c, it));
			check_call_ro(c, callee, callee->field.base, "an interface value", f->type);
			return res_view(c, n, check_indirect(c, n, set(callee, f->type)), callee->field.base);
		}
		st = is_ptropt(t) ? t->elem->elem : t->kind == TY_PTR ? t->elem : t;
		if ((st->kind == TY_STRUCT || st->kind == TY_ENUM) && (y = find_method(c, st, callee->field.name))) {
			if (is_ptropt(t))
				cerr(c, callee, E1143, "%s may be none; unwrap it with or { } first", t->name);
			return res_view(c, n, check_method_call(c, n, y, st), callee->field.base);
		}
		if (st->kind == TY_STRUCT) { /* s.f(args) with f a field of function type */
			const struct field *f;

			for (f = st->fields; f; f = f->next)
				if (strcmp(f->name, callee->field.name) == 0 && f->type->kind == TY_FN && !is_ptropt(t)) {
					check_call_ro(c, callee, callee, "a function value", f->type);
					return res_view(c, n, check_indirect(c, n, set(callee, f->type)), NULL);
				}
		}
		if (t->kind == TY_SLICE) { /* a list's methods are a slice's and its own; the name is the list's */
			static const char *const lm[] = { "push", "extend", "pop", "insert", "clear", "take" };
			static const char *const sm[] = { "sort", "get", "clone", "cptr", "join" };
			const char *cand[11];
			size_t nc = 0, i;
			int lst = list_place(callee->field.base);

			for (i = 0; lst && i < sizeof lm / sizeof *lm; i++)
				cand[nc++] = lm[i];
			for (i = 0; i < sizeof sm / sizeof *sm - (t->elem == &ty_string ? 0 : 1); i++)
				cand[nc++] = sm[i];
			cerr(c, callee, E1145, "%s has no method '%s' (%s%s%s)",
			     lst ? callee->field.base->unary.operand->ty->name : t->name, callee->field.name,
			     near_of(c, callee->field.name, cand, nc), lst ? "push, extend, pop, insert, clear, take, " : "",
			     t->elem == &ty_string ? "sort, get, clone, cptr, join" : "sort, get, clone, cptr");
		}
		if (t == &ty_string) {
			static const char *const sm[] = { "cstr", "bytes", "trim", "fields", "parse_int", "parse_float",
				"parse_decimal", "split", "index", "last_index", "replace", "contains", "starts_with", "ends_with" };

			cerr(c, callee, E1145, "string has no method '%s' (%scstr, bytes, trim, fields, parse_int, parse_float, "
			     "parse_decimal, split, index, last_index, replace, contains, starts_with, ends_with; the field .len)",
			     callee->field.name, near_of(c, callee->field.name, sm, sizeof sm / sizeof *sm));
		}
		check_failed_method(c, st, callee->field.name);
		{ /* a struct's or enum's methods, and its fields of function type */
			const struct sym *y;
			const struct field *f;
			const char **cand;
			size_t nc = 0;
			const char *r;

			for (y = c->methods; y; y = y->next)
				nc++;
			for (f = st->kind == TY_STRUCT ? st->fields : NULL; f; f = f->next)
				nc++;
			cand = arena_alloc(c->a, (nc + 1) * sizeof *cand);
			for (nc = 0, y = c->methods; y; y = y->next) {
				const struct type *rt = y->decl->fn.recv->ty;

				if ((rt->kind == TY_PTR ? rt->elem : rt) == st)
					cand[nc++] = y->name;
			}
			for (f = st->kind == TY_STRUCT ? st->fields : NULL; f; f = f->next)
				if (f->type->kind == TY_FN)
					cand[nc++] = f->name;
			r = nearest(callee->field.name, cand, nc);
			if (r)
				cerr(c, callee, E1145, "%s has no method '%s' (did you mean '%s'?)", t->name, callee->field.name, r);
		}
		cerr(c, callee, E1145, "%s has no method '%s'", t->name, callee->field.name);
	}
	{ /* any other expression of function type: fs[i](x), make()(x), (f)(x) */
		struct type *t = check_expr(c, callee, NULL);

		if (t->kind == TY_FN) {
			check_call_ro(c, callee, callee, "a function value", t);
			return res_view(c, n, check_indirect(c, n, t), NULL);
		}
		cerr(c, n, E1146, "cannot call a value of type %s", t->name);
	}
	return NULL; /* not reached */
}

/* ?&T(x): x must fit ?&T (a &T or none). The call node becomes x itself, typed ?&T. */
static struct type *check_optconv(struct checker *c, struct node *n)
{
	struct type *to = resolve_type(c, n->call.callee), *t;
	struct node *arg = n->call.args, *next = n->next;

	if (!arg || arg->next)
		cerr(c, n, E1147, "%s(...) takes exactly one argument", to->name);
	t = check_expr(c, arg, to);
	if (!fits(t, to) && is_ptropt(to)) /* ?&T(p) from a ?&void (or a C pointer) */
		return pcast(c, n, arg, t, to);
	if (!fits(t, to))
		cerr(c, arg, E1080, "cannot convert %s to %s", t->name, to->name);
	*n = *arg;
	n->next = next;
	n->ty = t;
	coerce(c, n, to);
	return to;
}

/* &S or ?&S for a G struct or enum S: may point into an arena (made with &S{...}). */
int is_sptr(const struct type *t)
{
	if (is_ptropt(t))
		t = t->elem;
	return t->kind == TY_PTR && (t->elem->kind == TY_STRUCT || t->elem->kind == TY_ENUM || t->list); /* a list: its header, made in an arena */
}



/* Calls nothing (so changes no map): an index on a path read in place. */
static int calm(const struct node *e)
{
	if (!e)
		return 1;
	switch (e->kind) {
	case N_INT: case N_FLOAT: case N_CHAR: case N_BOOL: case N_STR: case N_NONE: case N_IDENT:
		return 1;
	case N_UNARY: case N_WRAP: case N_PCAST:
		return calm(e->unary.operand);
	case N_BINARY:
		return calm(e->bin.lhs) && calm(e->bin.rhs);
	case N_FIELD:
		return calm(e->field.base);
	case N_INDEX:
		return calm(e->index.base) && calm(e->index.index);
	case N_COND:
		return calm(e->if_.cond) && calm(e->if_.then) && calm(e->if_.els);
	default:
		return 0;
	}
}

/* n reads part of base, a value taken out of a map (base->copy): the map's
 * storage is read in place up to n, and only what n produces is copied out
 * (nothing, unless it holds strings or slices). m[k].vals.len copies nothing,
 * m[k].name only the name. */
static struct type *taken(struct node *n, struct node *base, struct type *t)
{
	if (base->copy) {
		base->copy = 0;
		n->copy = is_owned(t);
	}
	return t;
}

/* Is e read out of a loop's map entry (k, v, v.f...)? */
static int borrowed_root(const struct node *e)
{
	for (;;) {
		if (e->kind == N_FIELD && e->field.base->ty && e->field.base->ty->kind != TY_PTR)
			e = e->field.base;
		else if ((e->kind == N_INDEX && e->index.base->ty->kind != TY_MAP) || e->kind == N_SLICE)
			e = e->kind == N_INDEX ? e->index.base : e->slice.base;
		else
			return e->kind == N_IDENT && e->sym && e->sym->borrowed;
	}
}

/* e is only read where it is, then let go: an interpolation's part, a
 * comparison's or concatenation's operand, a map key, a value stored into a
 * map (which copies it), print's argument. Taken out of a loop's entry, it
 * needn't be copied: the loop keeps the entry readable through the iteration,
 * whatever the body does to the map. (Through m[k] it must: a call later in
 * the expression could change m.) */
static void consume(struct node *e)
{
	while (e->kind == N_WRAP)
		e = e->unary.operand;
	if (e->copy && borrowed_root(e))
		e->copy = 0;
}

/* The m[k] a path read in place starts from (m[k].tags, m[k]), or NULL. */
static struct node *map_root(struct node *e)
{
	for (;;) {
		if (e->kind == N_FIELD && e->field.base->ty && e->field.base->ty->kind != TY_PTR)
			e = e->field.base;
		else if ((e->kind == N_INDEX && e->index.base->ty->kind != TY_MAP) || e->kind == N_SLICE)
			e = e->kind == N_INDEX ? e->index.base : e->slice.base;
		else
			return e->kind == N_INDEX && e->index.base->ty->kind == TY_MAP ? e : NULL;
	}
}

/* x := m[k] (or m[k].tags, or v.tags in a loop over a map), x immutable:
 * x names the entry, read in place, as a loop's v does; each use takes out
 * what it ends at. Through m[k], a borrow (n->copy) names the entry to the
 * end of x's block, so what the block overwrites or deletes stays readable
 * through x; through a loop's (or another such x's) entry, that one's
 * borrow already covers x's block, which lies inside it. */
static void borrow_let(struct node *n)
{
	struct node *v = n->let.value;

	if (n->let.is_mut || !v->copy || v->cloned)
		return;
	if (borrowed_root(v)) {
		v->copy = 0;
		n->sym->borrowed = 1;
	} else if (map_root(v)) {
		v->copy = 0;
		n->sym->borrowed = 1;
		n->copy = 1;
	}
}


/* Built-in functions. args() takes nothing, exit() an int, the rest one string. */
static void check_interp_part(struct checker *c, const struct node *part, const struct type *t);

static struct type *check_builtin(struct checker *c, struct node *n, struct sym *y)
{
	struct node *arg = n->call.args, *a;
	int nargs = 0;

	for (a = arg; a; a = a->next)
		nargs++;
	if (strcmp(y->name, "assert") == 0) { /* assert(cond), assert(cond, msg): panic unless cond */
		struct type *t;

		if (nargs < 1 || nargs > 2)
			cerr(c, n, E1148, "assert takes a condition and, if you like, a message: assert(ok, msg); got %d", nargs_of(n));
		if ((t = check_expr(c, arg, &ty_bool)) != &ty_bool)
			cerr(c, arg, E1149, "assert needs a bool, not %s", t->name);
		if (nargs == 2 && (t = check_expr(c, arg->next, &ty_string)) != &ty_string)
			cerr(c, arg->next, E1150, "assert's message is a string, not %s", t->name);
		return &ty_void;
	}
	if (strcmp(y->name, "assert_eq") == 0) { /* assert_eq(got, want): panic, showing both, unless equal */
		struct type *gt, *wt;

		if (nargs != 2)
			cerr(c, n, E1151, "assert_eq takes the value got and the value wanted: assert_eq(got, want)");
		gt = check_expr(c, arg, NULL);
		wt = check_expr(c, arg->next, gt);
		if (gt->kind != TY_INT && gt->kind != TY_FLOAT && gt != &ty_decimal && gt != &ty_bool && gt != &ty_string)
			cerr(c, arg, E1152, "assert_eq compares numbers, bools, strings and decimals, not %s (use assert(a == b))",
			     gt->name);
		if (wt != gt)
			cerr(c, arg->next, E1153, "assert_eq: got is %s, but want is %s", gt->name, wt->name);
		return &ty_void;
	}
	if (strcmp(y->name, "slab") == 0) { /* slab[T](): an empty slab */
		struct node *targs = n->call.callee->ident.targs;

		if (nargs || !targs || targs->next)
			cerr(c, n, E1154, "slab[T]() makes an empty slab: one type argument, no arguments");
		return slab_type(c, resolve_value_type(c, targs));
	}
	if (strcmp(y->name, "cell") == 0) { /* cell[T](v), cell(v): a map literal with the one slot, keyed by true */
		struct node *k = node_new(c->a, N_BOOL, n->line, n->col), *targs = n->call.callee->ident.targs;
		struct type *v = NULL, *vt, *t;

		if (nargs != 1)
			cerr(c, n, E1155, "cell(v) takes the first value (cell[?T](none) for none)");
		if (targs) {
			if (targs->next)
				cerr(c, n, E1156, "cell takes one type argument: cell[T](v)");
			v = resolve_value_type(c, targs);
		}
		vt = check_expr(c, arg, v);
		if (!v) {
			if (vt == &ty_none || vt == &ty_void || vt == &ty_error)
				cerr(c, arg, E1157, "cell(%s) needs its type: cell[T](v)", vt == &ty_none ? "none" : "...");
			v = vt;
		}
		if (!fits(vt, v))
			cerr(c, arg, E1158, "cell value must be %s, got %s", v->name, vt->name);
		coerce(c, arg, v);
		t = cell_type(c, v);
		k->bool_.value = 1;
		set(k, &ty_bool);
		n->kind = N_MLIT;
		n->mlit.type = NULL;
		n->mlit.keys = k;
		n->mlit.vals = arg;
		return t;
	}
	if (strcmp(y->name, "flush") == 0) { /* stdout's buffer, now */
		if (nargs)
			cerr(c, n, E1160, "flush() takes no arguments; got %d", nargs_of(n));
		uses_flush = 1;
		return type_result(c->a, &ty_void); /* the first write error since the last flush() */
	}
	if (strcmp(y->name, "yield") == 0) { /* let the other tasks run */
		if (nargs)
			cerr(c, n, E1161, "yield() takes no arguments; got %d", nargs_of(n));
		uses_tasks = 1;
		return &ty_void;
	}
	if (strncmp(y->name, "wait_", 5) == 0) {
		/* this task, until the file descriptor is readable / writable; the
		 * _for forms for at most ms milliseconds */
		int timed = strstr(y->name, "_for") != NULL;

		if (nargs != 1 + timed)
			cerr(c, n, timed ? E1162 : E1163,
			     timed ? "%s(fd, ms) takes two arguments" : "%s(fd) takes one argument", y->name);
		if (!is_int(check_expr(c, n->call.args, &ty_int))) /* a C descriptor: often an i32 */
			cerr(c, n->call.args, E1164, "%s needs a file descriptor (an integer)", y->name);
		if (timed)
			check_arg(c, n->call.args->next, &ty_i64, "", y->name);
		uses_tasks = 1;
		return type_result(c->a, &ty_void); /* fails when the task is cancelled (or the time runs out) */
	}
	if (strcmp(y->name, "parallel") == 0) { /* parallel(n, work) []T: work(i, n) on n threads */
		struct node *nn = n->call.args, *work = nn ? nn->next : NULL;
		struct type *wt;
		int i;

		if (nargs != 2)
			cerr(c, n, E1165, "parallel(n, work) takes two arguments: work(i, n) runs on each of n threads "
			     "(bind it to what they share: parallel(n, bind(f, data)))");
		check_arg(c, nn, &ty_int, "", "parallel");
		wt = check_expr(c, work, NULL);
		if (wt->kind != TY_FN || wt->nparams != 2 || wt->params[0] != &ty_int || wt->params[1] != &ty_int ||
		    wt->elem == &ty_void)
			cerr(c, work, E1166, "parallel's work is a function fn(i int, n int) T (bound to what the threads share), got %s",
			     wt->name);
		uses_threads = 1;
		for (i = 0; i < npar_types && par_types[i] != wt->elem; i++) {
		}
		if (i == npar_types) {
			if (npar_types == 256)
				cerr(c, n, E1167, "too many kinds of parallel calls");
			par_types[npar_types++] = wt->elem;
		}
		return type_slice(c->a, wt->elem);
	}
	if (strcmp(y->name, "sleep") == 0) { /* this task, for ms milliseconds */
		if (nargs != 1)
			cerr(c, n, E1168, "sleep(ms) takes one argument; got %d", nargs_of(n));
		check_arg(c, n->call.args, &ty_i64, "", "sleep");
		uses_tasks = 1;
		return type_result(c->a, &ty_void); /* fails when the task is cancelled */
	}
	if (strcmp(y->name, "cview") == 0) { /* cview(p, n): n bytes of C memory as a string, no copy */
		if (nargs != 2)
			cerr(c, n, E1170, "cview takes a pointer and a length: cview(p, n)");
		check_arg(c, arg, char_ptr(c), "", y->name);
		if (!is_int(check_expr(c, arg->next, &ty_int)))
			cerr(c, arg->next, E1171, "cview(p, n) needs an integer length");
		return &ty_string;
	}
	if (strcmp(y->name, "error") == 0) { /* error(msg), error(kind, msg), error(kind, code, msg), error(e) */
		struct type *ev = type_error_value(c->a), *t;
		int fails = n == c->ret_value; /* returned: a failure, unless the function returns an Error */

		if (fails && c->ret->kind != TY_RESULT && (is_wrapped(c->ret) ? c->ret->elem : c->ret) == ev)
			fails = 0;
		if (nargs < 1 || nargs > 3)
			cerr(c, n, E1172, "error takes a message: error(msg), error(kind, msg), error(kind, code, msg) or error(e)");
		if (nargs == 1) {
			t = check_expr(c, arg, &ty_string);
			if (t == ev)
				return fails ? &ty_error : ev;
			if (!fits(t, &ty_string))
				cerr(c, arg, E1173, "error takes a message (a string) or an Error, not %s", t->name);
			coerce(c, arg, &ty_string);
			return fails ? &ty_error : ev;
		}
		if (nargs > 1) {
			check_arg(c, arg, type_error_kind(c->a), "", "error");
			arg = arg->next;
		}
		if (nargs > 2) { /* the code: any integer type (often a C errno, an i32) */
			if (!is_int(check_expr(c, arg, &ty_int)))
				cerr(c, arg, E1174, "error's code must be an integer");
			arg = arg->next;
		}
		check_arg(c, arg, &ty_string, "", "error");
		return fails ? &ty_error : ev;
	}
	if (strcmp(y->name, "bind") == 0)
		return check_bind(c, n, NULL);
	if (nargs != 1)
		cerr(c, n, E1175, "%s takes exactly one argument", y->name);
	if (strcmp(y->name, "lift") == 0) {
		struct type *t = check_expr(c, arg, NULL);

		if (t == &ty_void || t == &ty_error || t == &ty_none)
			cerr(c, arg, E1176, "lift needs a value");
		if (has_slab(t))
			cerr(c, arg, E1177, "lift can't copy a slab (%s): its handles name its slots; make it outside the pool",
			     t->name);
		if (has_sptr(t)) {
			if (t->kind == TY_CHAN)
				cerr(c, arg, E1178, "lift can't copy a channel (%s); make it outside the pool", t->name);
			if (t->kind == TY_FN)
				cerr(c, arg, E1179, "lift can't copy a function value (%s): it may be bound to "
				     "memory of the pool; make it outside the pool", t->name);
			if (t->kind == TY_IFACE)
				cerr(c, arg, E1180, "lift can't copy an interface value (%s): it holds a pointer; "
				     "allocate what it points to outside the pool", t->name);
			if (is_sptr(t))
				cerr(c, arg, E1181, "lift can't copy a pointer (%s); allocate it outside the pool", t->name);
			cerr(c, arg, E1182, "lift can't copy pointers (%s holds a pointer to a struct); allocate it outside the pool",
			     t->name);
		}
		return t;
	}
	if (strcmp(y->name, "exit") == 0) {
		check_arg(c, arg, &ty_int, "", y->name);
		return &ty_void;
	}
	if (arg && !arg->next && strstr(y->name, "print")) { /* print, println, eprint, eprintln */
		struct type *t = check_expr(c, arg, &ty_string);

		if (is_list_t(t) && t->elem->elem == &ty_u8) { /* print(l): its view */
			coerce(c, arg, t->ro ? type_cslice(c->a, &ty_u8) : t->elem);
			t = arg->ty;
		}
		if (is_num(t) || t == &ty_bool) { /* println(n) is println("${n}"): a number or a bool, as text */
			struct node *part = node_new(c->a, arg->kind, arg->line, arg->col),
			            *lit = node_new(c->a, N_INTERP, arg->line, arg->col);

			*part = *arg;
			part->next = NULL;
			*arg = *lit; /* (arg is the call's only argument: its next is NULL too) */
			arg->interp.parts = part;
			arg->ty = &ty_string;
			check_interp_part(c, part, t);
			consume(part);
			return &ty_void;
		}
		consume(arg);
		if (t != &ty_string && t != type_slice(c->a, &ty_u8) && t != type_cslice(c->a, &ty_u8))
			cerr(c, arg, E1183, "cannot use %s as a string, a number, a bool or []u8 in argument to %s", t->name,
			     y->name);
		return &ty_void;
	}
	check_arg(c, arg, &ty_string, "", y->name); /* panic(msg) */
	return &ty_void;
}

/* What a channel may carry: values copied whole (no pointers, maps or
 * channels, which would refer to memory of the sending task) */
static int sendable(const struct type *t)
{
	const struct field *f;

	switch (t->kind) {
	case TY_BOOL: case TY_INT: case TY_FLOAT: case TY_DEC: case TY_STRING: case TY_PARAM: case TY_ID:
		return 1; /* a type parameter: its instances are checked */
	case TY_SLICE:
		return sendable(t->elem);
	case TY_OPTION:
		return !is_ptropt(t) && sendable(t->elem);
	case TY_STRUCT: case TY_ENUM:
		for (f = t->fields; f; f = f->next)
			if (f->type != &ty_void && !sendable(f->type))
				return 0;
		return 1;
	default:
		return 0;
	}
}

/* d.round(scale), d.round_even(scale), d.trunc(scale), d.div(b, scale)
 * decimal; d.scale() int; d.abs() decimal */
static struct type *check_dec_method(struct checker *c, struct node *n)
{
	const char *m = n->call.callee->field.name;
	struct node *a = n->call.args;
	int nargs = 0, want;

	for (; a; a = a->next)
		nargs++;
	if (strcmp(m, "round") == 0 || strcmp(m, "round_even") == 0 || strcmp(m, "trunc") == 0)
		want = 1;
	else if (strcmp(m, "div") == 0)
		want = 2;
	else if (strcmp(m, "scale") == 0 || strcmp(m, "abs") == 0)
		want = 0;
	else
		cerr(c, n->call.callee, E1184, "decimal has no method '%s' (round, round_even, trunc, div, scale, abs)", m);
	if (nargs != want)
		cerr(c, n, E1185, "%s() takes %s", m, want == 0 ? "no arguments" : want == 1 ? "the scale" : "a decimal and the scale");
	if (want == 2) {
		check_arg(c, n->call.args, &ty_decimal, "", m);
		check_arg(c, n->call.args->next, &ty_i64, "", m);
	} else if (want == 1) {
		check_arg(c, n->call.args, &ty_i64, "", m);
	}
	return strcmp(m, "scale") == 0 ? &ty_int : &ty_decimal;
}

/* ch.send(v), ch.recv() ?T, ch.close() */
static struct type *check_chan_method(struct checker *c, struct node *n, struct type *t)
{
	const char *m = n->call.callee->field.name;
	struct node *a;
	int nargs = 0;

	for (a = n->call.args; a; a = a->next)
		nargs++;
	uses_tasks = 1;
	if (strcmp(m, "send") == 0 || strcmp(m, "send_for") == 0) { /* send_for(v, ms) */
		if (nargs != 1 + (m[4] == '_'))
			cerr(c, n, m[4] == '_' ? E1186 : E1187,
			     m[4] == '_' ? "send_for(v, ms) takes a value and milliseconds" : "send() takes one value");
		check_arg(c, n->call.args, t->elem, "", m);
		if (m[4] == '_')
			check_arg(c, n->call.args->next, &ty_i64, "", m);
		return type_result(c->a, &ty_void); /* fails when the task is cancelled (or the time runs out) */
	}
	if (strcmp(m, "recv_for") == 0) { /* recv_for(ms) */
		if (nargs != 1)
			cerr(c, n, E1188, "recv_for(ms) takes milliseconds; got %d", nargs_of(n));
		check_arg(c, n->call.args, &ty_i64, "", m);
		return type_result(c->a, type_option(c->a, t->elem));
	}
	if (strcmp(m, "recv") != 0 && strcmp(m, "close") != 0)
		cerr(c, n->call.callee, E1189, "%s has no method '%s' (send, recv, send_for, recv_for, close)", t->name, m);
	if (nargs)
		cerr(c, n, E1117, "%s() takes no arguments", m);
	/* recv: !?T (none once closed and empty; fails when the task is cancelled) */
	return m[0] == 'r' ? type_result(c->a, type_option(c->a, t->elem)) : &ty_void;
}

/* m.get(k) ?V, m.has(k) bool, m.delete(k), m.keys() []K (insertion order) */
static struct type *check_map_method(struct checker *c, struct node *n, struct type *t)
{
	const char *m = n->call.callee->field.name;
	struct node *a;
	int nargs = 0, want = 1;
	struct type *r = NULL;

	for (a = n->call.args; a; a = a->next)
		nargs++;
	if (t->cell) {
		struct node *base = n->call.callee->field.base, *k;

		if (strcmp(m, "get") == 0 || strcmp(m, "set") == 0) /* 0.23.0: one access form */
			cerr(c, n->call.callee, E1190, "a cell is read with c[] and written with c[] = v (get() and set(v) "
			     "went in 0.23.0)");
		else
			cerr(c, n->call.callee, E1191, "%s has no method '%s' (c[] reads it, c[] = v writes it)", t->name, m);
		k = node_new(c->a, N_BOOL, n->line, n->col); /* c.get() is c[true], a read that copies out */
		k->bool_.value = 1;
		n->kind = N_INDEX;
		n->index.base = base;
		n->index.index = k;
		n->pub = 1; /* a cell's own access: indexing a cell is otherwise refused */
		return check_expr(c, n, NULL);
	}
	if (t->slab) { /* s.add(v) id[T], s.remove(h) bool; get and has as a map's */
		if (strcmp(m, "add") == 0) {
			struct type *vt;

			if (nargs != 1)
				cerr(c, n, E1192, "add(v) takes the value to add");
			vt = check_expr(c, n->call.args, t->elem);
			if (!fits(vt, t->elem))
				cerr(c, n->call.args, E1193, "cannot add %s to %s", vt->name, t->name);
			coerce(c, n->call.args, t->elem);
			consume(n->call.args); /* copied in, as m[k] = v */
			return t->key;
		}
		if (strcmp(m, "remove") == 0)
			r = &ty_bool;
		else if (strcmp(m, "get") == 0)
			r = type_option(c->a, got_elem(c, n->call.callee, t));
		else if (strcmp(m, "has") == 0)
			r = &ty_bool;
		else
			cerr(c, n->call.callee, E1194, "%s has no method '%s' (add, get, has, remove; for h, v in s for its entries)",
			     t->name, m);
	} else if (strcmp(m, "get") == 0)
		r = type_option(c->a, got_elem(c, n->call.callee, t));
	else if (strcmp(m, "has") == 0)
		r = &ty_bool;
	else if (strcmp(m, "remove") == 0)
		r = &ty_bool; /* whether the key was there */
	else if (strcmp(m, "delete") == 0)
		cerr(c, n->call.callee, E1195, "a map has remove(k), which says whether the key was there; delete(k) is gone (0.25.0)");
	else if (strcmp(m, "keys") == 0)
		r = type_slice(c->a, t->key), want = 0;
	else
		cerr(c, n->call.callee, E1196, "%s has no method '%s' (get, has, remove, keys)", t->name, m);
	if (nargs != want)
		cerr(c, n, E1185, "%s() takes %s", m, want ? "one key" : "no arguments");
	if (want)
		check_arg(c, n->call.args, t->key, "", m);
	return r; /* delete needs no mut binding: a map is a reference, like m[k] = v */
}

/* String methods; NULL if there is no such method. */
static struct type *check_str_method(struct checker *c, struct node *n)
{
	const char *m = n->call.callee->field.name;
	struct type *r = NULL;
	struct node *a;
	int want = 0, nargs = 0;

	if (strcmp(m, "cstr") == 0)
		r = char_ptr(c);
	else if (strcmp(m, "bytes") == 0) /* the string's own bytes, read-only: no copy */
		r = type_cslice(c->a, &ty_u8);
	else if (strcmp(m, "trim") == 0)
		r = &ty_string;
	else if (strcmp(m, "fields") == 0)
		r = type_slice(c->a, &ty_string);
	else if (strcmp(m, "parse_int") == 0)
		r = type_result(c->a, &ty_i64);
	else if (strcmp(m, "parse_float") == 0)
		r = type_result(c->a, &ty_f64);
	else if (strcmp(m, "parse_decimal") == 0)
		uses_decimal = 1, r = type_result(c->a, &ty_decimal);
	else if (strcmp(m, "split") == 0)
		r = type_slice(c->a, &ty_string), want = 1;
	else if (strcmp(m, "index") == 0 || strcmp(m, "last_index") == 0)
		r = type_option(c->a, &ty_int), want = 1;
	else if (strcmp(m, "replace") == 0)
		r = &ty_string, want = 2;
	else if (strcmp(m, "contains") == 0 || strcmp(m, "starts_with") == 0 || strcmp(m, "ends_with") == 0)
		r = &ty_bool, want = 1;
	if (!r)
		return NULL;
	for (a = n->call.args; a; a = a->next)
		nargs++;
	if (nargs != want)
		cerr(c, n, E1185, "%s() takes %s", m, want == 2 ? "two string arguments" : want ? "one string argument" : "no arguments");
	for (a = n->call.args; a; a = a->next)
		check_arg(c, a, &ty_string, "", m);
	return r;
}

/* f()? : propagate failure to the caller, yield the success value. */
static struct type *check_prop(struct checker *c, struct node *n)
{
	struct node *call = n->unary.operand;
	struct type *w;

	c->allow_wrapped = call->kind == N_CALL || call->kind == N_COND;
	w = check_expr(c, call, NULL);
	c->allow_wrapped = 0;
	if (w->kind != TY_RESULT && w->kind != TY_OPTION)
		cerr(c, n, E1197, "? needs a !T or ?T value, got %s", w->name);
	if (c->in_defer)
		cerr(c, n, E1198, "? cannot be used in a deferred statement");
	if (c->ret->kind != w->kind)
		cerr(c, n, E1199, "? on %s needs the enclosing function to return %s",
		     w->name, w->kind == TY_RESULT ? "!T" : "?T");
	return w->elem;
}

static int diverges(const struct node *n)
{
	const struct node *s;

	switch (n->kind) {
	case N_RETURN:
	case N_BREAK:
	case N_CONTINUE:
		return 1;
	case N_CALL:
		return is_panic(n);
	case N_BLOCK:
		if (!n->block.stmts)
			return 0;
		for (s = n->block.stmts; s->next; s = s->next) {
		}
		return diverges(s);
	case N_IF:
		return n->if_.els && diverges(n->if_.then) && diverges(n->if_.els);
	case N_MATCH:
		for (s = n->match.arms; s; s = s->next)
			if (!diverges(s->arm.body))
				return 0;
		return 1;
	default:
		return 0;
	}
}

/* f() or { ... }: the block runs on failure (with err for !T) and must give a
 * value of the success type as its last statement, or leave. */
static struct type *check_or(struct checker *c, struct node *n, int need_value, struct type *want)
{
	struct node *call = n->or_.expr, *s, *last = NULL;
	struct type *w, *inner, *t;
	struct scope sc;

	c->allow_wrapped = call->kind == N_CALL || call->kind == N_COND;
	w = check_expr(c, call, NULL);
	c->allow_wrapped = 0;
	if (w->kind != TY_RESULT && w->kind != TY_OPTION)
		cerr(c, call, E1200, "or { } needs a !T or ?T value, got %s", w->name);
	inner = w->elem;
	need_value = need_value && inner != &ty_void;
	if (need_value && want && want->kind == TY_OPTION && want->elem == inner) {
		inner = want; /* x or { none } where a ?T is wanted: the or gives a ?T (aux 1) */
		n->aux = 1;
	}
	push(c, &sc);
	if (w->kind == TY_RESULT) { /* err (or its name): declared when the block uses it */
		sc.pending = n;
		sc.pname = n->or_.name ? n->or_.name : "err";
		sc.ppool = c->pool_depth;
		if (n->or_.name && strcmp(n->or_.name, "C") == 0)
			cerr(c, n, E1007, "'C' is reserved");
	} else if (n->or_.name) {
		cerr(c, n, E1201, "an option has no error to name: write or { ... }");
	}
	for (s = n->or_.block->block.stmts; s; s = s->next)
		last = s;
	for (s = n->or_.block->block.stmts; s != last; s = s->next)
		check_stmt(c, s);
	if (!last) {
		if (need_value)
			cerr(c, n->or_.block, E1202, "or block must give a value of type %s, or return/break/continue/panic",
			     inner->name);
	} else if (last->kind >= N_IDENT) {
		int stmt_like = last->kind == N_CALL || last->kind == N_PROP || last->kind == N_OR;

		if (last->kind == N_OR && !need_value)
			t = set(last, check_or(c, last, 0, NULL));
		else
			t = check_expr(c, last, inner == &ty_void ? NULL : inner);
		if (need_value) {
			if (inner->kind == TY_PTR && !inner->ro && t->kind == TY_PTR && t->ro && t->elem == inner->elem)
				inner = t; /* p or { q }, q a const &T: the or gives one (the same pointer) */
			if (fits(t, inner)) {
				n->or_.value = last;
				coerce(c, last, inner);
			}
			else if (!is_panic(last))
				cerr(c, last, E1203, "or block must end with a value of type %s or return/break/continue/panic, got %s",
				     inner->name, t->name);
		} else if (!stmt_like) {
			if (inner == &ty_void)
				cerr(c, last, E1204, "or block of %s can't give a value", w->name);
			if (!fits(t, inner))
				cerr(c, last, E1205, "or block value must be %s, got %s", inner->name, t->name);
			n->or_.value = last; /* evaluated, result discarded */
		}
	} else {
		check_stmt(c, last);
		if (need_value && !diverges(last))
			cerr(c, last, E1206, "or block must end with a value of type %s or return/break/continue/panic",
			     inner->name);
	}
	pop(c);
	if (n->or_.name && w->kind == TY_RESULT && !n->sym)
		cerr(c, n, E1207, "the error is named '%s' but not used: write or { ... }", n->or_.name);
	return inner;
}

/* Values whose all-zero bytes are a value: numbers, bool, decimal, string,
 * slices, options (none), structs of these. Not pointers, maps, channels or
 * function values (never null), nor enums. */
static int zeroable(const struct type *t)
{
	const struct field *f;

	switch (t->kind) {
	case TY_BOOL: case TY_INT: case TY_FLOAT: case TY_DEC: case TY_STRING: case TY_SLICE: case TY_OPTION:
	case TY_PARAM: /* checked again in each instance */
		return 1;
	case TY_STRUCT:
		for (f = t->fields; f; f = f->next)
			if (!zeroable(f->type))
				return 0;
		return 1;
	default:
		return 0;
	}
}

/* []T.zero(n): n zero values (the callee's base is the bare []T) */
static struct type *check_zero(struct checker *c, struct node *n)
{
	struct node *callee = n->call.callee, *base = callee->field.base;
	struct type *st = type_slice(c->a, resolve_value_type(c, base->alit.type)), *t;

	set(base, st);
	if (strcmp(callee->field.name, "zero") != 0)
		cerr(c, callee, E1208, "%s is a type; did you mean %s.zero(n) or %s{}?", st->name, st->name, st->name);
	if (!zeroable(st->elem))
		cerr(c, n, E1209, "%s.zero(n): %s has no zero value (pointers, maps, channels, function values and enums "
		     "need a value; push them)", st->name, st->elem->name);
	if (!n->call.args || n->call.args->next)
		cerr(c, n, E1210, "zero takes exactly one argument (the length); got %d", nargs_of(n));
	t = check_expr(c, n->call.args, &ty_int);
	if (t != &ty_int)
		cerr(c, n->call.args, E1211, "the length must be an int, got %s; convert with int(...)", t->name);
	if (neg_const(n->call.args))
		cerr(c, n->call.args, E1212, "a length can't be negative");
	return st;
}

/* [a, b, c] takes its element type from []T{...}, from context, or from the
 * first element that isn't an untyped literal (else from the first element). */
static struct type *check_array_lit(struct checker *c, struct node *n, struct type *want)
{
	struct node *x, *done = NULL;
	struct type *elem;
	int rolit = 0;

	if (n->alit.bare)
		cerr(c, n, E1213, "a type is not a value: []T{} is an empty slice, []T.zero(n) n zero values");
	if (n->alit.type) {
		elem = resolve_value_type(c, n->alit.type);
	} else if (want && want->kind == TY_SLICE) {
		elem = want->elem;
	} else {
		if (!n->alit.elems)
			cerr(c, n, E1214, "an empty literal needs a type: []T{}");
		for (done = n->alit.elems; done && is_lit(done); done = done->next) {
		}
		if (!done)
			done = n->alit.elems;
		elem = check_expr(c, done, NULL);
		if (elem == &ty_void || elem == &ty_error || elem == &ty_none)
			cerr(c, done, E1215, "a slice element needs a value");
	}
	for (x = n->alit.elems; x; x = x->next) {
		struct type *t;

		if (x == done)
			continue;
		t = check_expr(c, x, elem);
		if (!fits(t, elem) && !n->alit.type && !(want && want->kind == TY_SLICE) && c->fn &&
		    !mkmuted("fnjoin") && fn_join(c, elem, t))
			elem = fn_join(c, elem, t); /* item 6: the elements' join (those before fit it too) */
		if (!fits(t, elem) && want && want->kind == TY_SLICE && want->ro && want->elem == elem &&
		    constify(c, elem) && fits(t, constify(c, elem)) && !mkmuted("rolit")) {
			rolit = 1; /* a read-only element of a slice only read: [n] for a parameter not mut (item 2) */
			continue;
		}
		if (!fits(t, elem))
			marks_note(c, x), cerr(c, x, E1216, "slice element must be %s, got %s", elem->name, t->name);
		coerce(c, x, elem);
	}
	if (n->alit.list)
		return type_list(c->a, elem); /* list[T]{...}: a new list of the elements */
	if (rolit)
		return type_cslice(c->a, elem);
	return type_slice(c->a, elem);
}

/* base.name where base is a struct or a pointer to one (auto-deref, one level). */
/* " (did you mean 'x'?)" from st's fields, or "" */
static const char *near_field(struct checker *c, const struct type *st, const char *name)
{
	const struct field *f;
	const char **cand;
	size_t n = 0;
	const char *r;

	for (f = st->fields; f; f = f->next)
		n++;
	cand = arena_alloc(c->a, (n + 1) * sizeof *cand);
	for (n = 0, f = st->fields; f; f = f->next)
		cand[n++] = f->name;
	r = nearest(name, cand, n);
	return r ? sfmt(c, " (did you mean '%s'?)", r) : "";
}

static struct type *field_type(struct checker *c, struct node *n, struct type *t)
{
	struct type *st = t->kind == TY_PTR ? t->elem : t;
	struct field *f;

	if (is_ptropt(t))
		cerr(c, n, E1143, "%s may be none; unwrap it with or { } first", t->name);
	if (st->kind == TY_CNAME && !st->cstruct)
		cerr(c, n, E1217, "%s has no declared fields; declare the ones you need: struct %s { name type ... }"
		     " (or type %s struct { ... } for a typedef)", t->name, st->name, st->name);
	if (st->kind != TY_STRUCT && st->kind != TY_CNAME)
		cerr(c, n, E1218, "%s has no fields", t->name);
	for (f = st->fields; f; f = f->next)
		if (strcmp(f->name, n->field.name) == 0)
			return f->type;
	check_failed_method(c, st, n->field.name);
	cerr(c, n, E1219, "%s has no field '%s'%s", st->name, n->field.name, near_field(c, st, n->field.name));
	return NULL; /* not reached */
}

/* Variant name of enum t (its index in *at), or an error. */
static const struct field *find_variant(struct checker *c, const struct node *n, const struct type *t,
                                        const char *name, int *at)
{
	const struct field *f;
	int i = 0;

	for (f = t->fields; f; f = f->next, i++)
		if (strcmp(f->name, name) == 0) {
			*at = i;
			return f;
		}
	cerr(c, n, E1220, "%s has no variant '%s'", t->name, name);
	return NULL; /* not reached */
}

/* Name{field: value, ...}: every field exactly once, no zero values.
 * Enum.Variant{...} does the same for the variant's payload. */
static struct type *check_struct_lit(struct checker *c, struct node *n)
{
	struct sym *y = lookup(c, n->slit.name);
	struct type *st;
	struct field *f;
	struct node *init, *other;

	check_poison(c, y);

	if (!n->slit.mod && y && y->kind == SYM_MODULE && n->slit.variant) { /* m.S{...}: the parser saw name.variant */
		n->slit.mod = n->slit.name;
		n->slit.name = n->slit.variant;
		n->slit.variant = NULL;
	}
	if (n->slit.mod) {
		struct sym *m = module_sym(c, n, n->slit.mod);

		y = lookup_in(c, m->mod, n->slit.name);
		if (!y)
			cerr(c, n, E1002, "module %s has no '%s'", m->name, n->slit.name);
		check_pub(c, n, m, y);
	}
	if (y && y->kind == SYM_TYPE && (y->gen || n->slit.targs) && !n->slit.variant) { /* Name[T]{...} */
		struct node tn;

		memset(&tn, 0, sizeof tn);
		tn.kind = N_TNAME;
		tn.line = n->line;
		tn.col = n->col;
		tn.ident.name = n->slit.name;
		tn.ident.mod = n->slit.mod;
		tn.ident.targs = n->slit.targs;
		st = resolve_type(c, &tn);
	} else if (n->slit.targs) {
		cerr(c, n, E1221, "%s is not a generic struct", n->slit.name);
	} else if (n->slit.variant) {
		const struct field *v;

		if (!y || y->kind != SYM_TYPE || y->type->kind != TY_ENUM)
			cerr(c, n, E1222, "%s is not an enum", n->slit.name);
		v = find_variant(c, n, y->type, n->slit.variant, &n->aux);
		if (v->type == &ty_void)
			cerr(c, n, E1223, "%s.%s has no fields: write %s.%s", y->name, v->name, y->name, v->name);
		st = v->type;
	} else {
		if (!y || y->kind != SYM_TYPE || y->type->kind != TY_STRUCT)
			cerr(c, n, E1224, "%s is not a struct", n->slit.name);
		st = y->type;
	}
	for (init = n->slit.inits; init; init = init->next) {
		struct type *t;

		for (f = st->fields; f && strcmp(f->name, init->finit.name) != 0; f = f->next) {
		}
		if (!f)
			cerr(c, init, E1219, "%s has no field '%s'%s", st->name, init->finit.name, near_field(c, st, init->finit.name));
		for (other = n->slit.inits; other != init; other = other->next)
			if (strcmp(other->finit.name, init->finit.name) == 0)
				cerr(c, init, E1225, "field '%s' given twice", init->finit.name);
		t = check_expr(c, init->finit.value, f->type);
		if (!fits(t, f->type))
			iface_hint(c, init->finit.value, t, f->type);
		if (!fits(t, f->type))
			marks_note(c, init->finit.value), fnmark_note(init->finit.value, t, f->type), cerr(c, init->finit.value, E1226, "cannot use %s as %s for field '%s'",
			     t->name, f->type->name, f->name);
		coerce(c, init->finit.value, f->type);
		init->ty = f->type;
	}
	for (f = st->fields; f; f = f->next) {
		for (init = n->slit.inits; init && strcmp(init->finit.name, f->name) != 0; init = init->next) {
		}
		if (!init)
			cerr(c, n, E1227, "missing field '%s' in %s literal", f->name, st->name);
	}
	return n->slit.variant ? y->type : st;
}

static void check_interp_part(struct checker *c, const struct node *x, const struct type *t)
{
	if (t->kind != TY_INT && t->kind != TY_FLOAT && t != &ty_decimal && t != &ty_bool && t != &ty_string &&
	    t->kind != TY_ID) /* a handle prints as its number, u64(h) */
		cerr(c, x, E1228, "cannot interpolate %s (only numbers, bools, strings and ids)", t->name);
}

/* ${x:spec}: the spec must suit x's type. */
static struct type *check_fmt(struct checker *c, struct node *n)
{
	struct node *x = n->fmt.expr;
	struct type *t = check_expr(c, x, NULL);
	char v = n->fmt.verb;

	check_interp_part(c, x, t);
	if (v && strchr("dxXob", v) && !is_int(t))
		cerr(c, n, E1229, "format verb '%c' needs an integer, got %s", v, t->name);
	if ((v == 'f' || v == 'e') && t->kind != TY_FLOAT && !(v == 'f' && t == &ty_decimal))
		cerr(c, n, E1230, "format verb '%c' needs a float, got %s", v, t->name);
	if (n->fmt.prec >= 0 && t->kind != TY_FLOAT && t != &ty_decimal)
		cerr(c, n, E1231, "a precision (.%d) needs a float or a decimal, got %s", n->fmt.prec, t->name);
	if (n->fmt.zero && !is_num(t))
		cerr(c, n, E1232, "zero padding needs a number, got %s", t->name);
	return &ty_string;
}

static void check_cond(struct checker *c, struct node *e);

static struct type *check_sel_op(struct checker *c, struct node *n);
static struct type *check_select(struct checker *c, struct node *n);

static struct type *check_expr1(struct checker *c, struct node *n, struct type *want);
static struct sym *path_root(const struct node *n);

/* The variable a path starts from (x in x, x.f, x[i], x[a..b], *x), or NULL */
static struct sym *path_root(const struct node *n)
{
	for (;;) {
		if (n->kind == N_FIELD)
			n = n->field.base;
		else if (n->kind == N_INDEX)
			n = n->index.base;
		else if (n->kind == N_SLICE)
			n = n->slice.base;
		else if ((n->kind == N_UNARY && (n->unary.op == T_STAR || n->unary.op == T_AMP)) || n->kind == N_WRAP ||
		         n->kind == N_PROP || n->kind == N_PCAST)
			n = n->unary.operand; /* (&x: what it points to is x; &T(p): what p points to) */
		else
			return n->kind == N_IDENT && n->sym && n->sym->kind == SYM_VAR ? n->sym : NULL;
	}
}

/* path n is used as a writer: its root's mut is needed */
static void mut_use(const struct node *n)
{
	struct sym *y = path_root(n);
	const struct node *b = n, *a;
	int k;

	if (mkmuted("use"))
		return;
	for (k = 0; y && k < 64; y = mkmuted("alias") ? NULL : y->alias, k++) /* through the bindings made from it */
		y->mut_used = 1;
	/* item 2: written through a call's result (or a local bound to one): what it may come from is written */
	for (k = 0; b && k < 64 && !mkmuted("resuse"); k++) {
		if (b->kind == N_FIELD)
			b = b->field.base;
		else if (b->kind == N_INDEX)
			b = b->index.base;
		else if (b->kind == N_SLICE)
			b = b->slice.base;
		else if (b->kind == N_UNARY || b->kind == N_PROP || b->kind == N_WRAP || b->kind == N_PCAST)
			b = b->unary.operand;
		else if (b->kind == N_OR)
			b = b->or_.expr;
		else if (b->kind == N_IDENT && b->sym && b->sym->kind == SYM_VAR && b->sym->decl &&
		         b->sym->decl->kind == N_LET && b->sym->decl->let.value)
			b = b->sym->decl->let.value;
		else
			break;
	}
	if (b && b != n && b->kind == N_IDENT && b->sym && b->sym->kind == SYM_VAR && k < 64 && !mkmuted("resuse")) {
		mut_use(b); /* a local bound to o or { }, or to &T(p): written, what it came from is */
		return;
	}
	if (!b || b->kind != N_CALL || !b->rescall || !b->ty || k >= 64)
		return;
	if (b->rrecv && b->rrecv->ty && type_source(b->rrecv->ty, b->wty ? b->wty : b->ty))
		mut_use(b->rrecv);
	for (a = b->call.args; a; a = a->next)
		if (a->ty && type_source(a->ty, b->wty ? b->wty : b->ty))
			mut_use(a);
}

/* A writer gets n's address (&n, or n as a &T method's receiver): if n is a
 * variable, or fields of struct values in one, that variable's own storage
 * changes (modified: its mut is needed, not its root's); otherwise what n
 * reaches through a pointer is written (mut_use) */
static void addr_use(const struct node *n)
{
	const struct node *q = n;

	while (q->kind == N_FIELD && q->field.base->ty && q->field.base->ty->kind != TY_PTR)
		q = q->field.base;
	if (q->kind == N_IDENT && q->sym && q->sym->kind == SYM_VAR && !mkmuted("use"))
		q->sym->modified = 1;
	else
		mut_use(n);
}

/* Before an error that function type t doesn't fit want: if only marks
 * want lacks are in the way, a note saying where to write them (gx fix
 * doesn't edit a type) */
static void fnmark_note(const struct node *at, const struct type *t, const struct type *want)
{
	int i;

	if (t->kind == TY_OPTION)
		t = t->elem;
	if (want->kind == TY_OPTION)
		want = want->elem;
	if (t->kind != TY_FN || want->kind != TY_FN || !t->marked || t->nparams != want->nparams ||
	    t->elem != want->elem || (want->nowait && !t->nowait))
		return;
	for (i = 0; i < t->nparams; i++)
		if (t->params[i] != want->params[i])
			return;
	if (!(t->pmut & ~want->pmut) && !(t->pinto & ~want->pinto) && !(t->pkeep & ~want->pkeep) &&
	    !(t->wctx && !want->wctx))
		return;
	cnote(at, "the type asked for lacks marks this function has: where it is declared, write %s (by hand: "
	      "gx fix doesn't change a type)", t->name);
}

/* Before an error about writing through what n reads: if that is a
 * parameter read-only only because it isn't mut, a note at the
 * parameter saying so, so the error is explained in the function in hand
 * (TESTING 9). Through bindings made from it too. */
static void marks_note(struct checker *c, const struct node *n)
{
	struct sym *y = n ? path_root(n) : NULL;
	const struct node *b = n;
	int k;

	/* item 2: a result read-only because an argument was: say which */
	for (k = 0; b && k < 64; k++) {
		if (b->rosrc) {
			cnote(b->rosrc, "this argument is read-only here, and the call's result may come from it, so the "
			      "result is read-only too (a result is what you gave it, as you gave it)");
			marks_note(c, b->rosrc);
			return;
		}
		if (b->kind == N_FIELD)
			b = b->field.base;
		else if (b->kind == N_INDEX)
			b = b->index.base;
		else if (b->kind == N_SLICE)
			b = b->slice.base;
		else if (b->kind == N_UNARY || b->kind == N_PROP || b->kind == N_WRAP)
			b = b->unary.operand;
		else if (b->kind == N_IDENT && b->sym && b->sym->kind == SYM_VAR && b->sym->decl &&
		         b->sym->decl->kind == N_LET && b->sym->decl->let.value)
			b = b->sym->decl->let.value;
		else
			break;
	}
	decl_note(c, y);
}

/* y is read-only because its declaration lacks a mut: the note saying so,
 * if one would help */
static void decl_note(struct checker *c, struct sym *y)
{
	int k;

	if (y && y->decl && y->decl->kind == N_FOR && y->decl->sym == y && !y->decl->for_.is_mut && c->fn &&
	    y->decl->for_.coll && y->decl->for_.coll->ty &&
	    y->decl->for_.coll->ty->kind == TY_SLICE) { /* item 4: a loop's element */
		static struct node at;

		at = *y->decl;
		at.line = y->decl->for_.vline;
		at.col = y->decl->for_.vcol;
		cnote(&at, "'%s' isn't mut, as a loop's element (read-only): loop with `for mut %s in ...` to "
		      "change it in place (gx fix writes it)", y->name, y->name);
		return;
	}
	for (k = 0; y && y->alias && k < 64; k++) /* to the root of the names for its parts */
		y = y->alias;
	if (!y || !c->fn || !y->decl || !y->decl->ty || marks_exempt(y->decl->ty))
		return;
	if (y->decl->kind == N_LET && !y->decl->let.is_mut) { /* stage C */
		cnote(y->decl, "'%s' isn't mut, so it is read-only: declare it `mut %s := ...` to write through "
		      "it or hand it to a writer (gx fix writes it)", y->name, y->name);
		return;
	}
	if (y->decl->kind != N_PARAM || y->decl->param.is_mut)
		return;
	cnote(y->decl, "'%s' isn't mut, so it is read-only: declare it `%s` to write through it or hand it "
	      "to a writer (gx fix writes it)", y->name, marks_decl(y->decl, "mut"));
}

const char *marks_decl(const struct node *p, const char *add)
{
	static char buf[4][192];
	static int k;
	const struct type *t = p->ty;
	int keep = p->param.is_keep || strcmp(add, "keep") == 0, into = p->param.is_into || strcmp(add, "into") == 0;
	int mut = !into && (p->param.is_mut || strcmp(add, "mut") == 0);
	char *b = buf[k++ % 4];

	if (t && t->kind == TY_PTR && t->ro && p->param.type)
		snprintf(b, sizeof buf[0], "%s%s%s &%s", keep ? "keep " : "", into ? "into " : mut ? "mut " : "",
		         p->param.name, t->elem->name); /* (a receiver not mut: declared const &T under the marks) */
	else
		snprintf(b, sizeof buf[0], "%s%s%s %s", keep ? "keep " : "", into ? "into " : mut ? "mut " : "",
		         p->param.name, t ? t->name : "");
	return b;
}

/* check_expr1, and under a path read out whole, holding what can be
 * be written through, anywhere but as an argument for a read-only parameter,
 * uses its root as a writer (conservative: the warning that mut isn't
 * needed may miss some, never warns of a needed one; TESTING 9) */
static struct type *check_expr(struct checker *c, struct node *n, struct type *want)
{
	struct type *t = check_expr1(c, n, want);

	if (c->fn && t && c->path_base != n && c->ro_arg != n && c->let_init != n &&
	    (!is_ret(c, n) || mkmuted("retro")) && /* returned: as writable as given (item 2) */
	    (n->kind == N_IDENT || n->kind == N_FIELD || n->kind == N_INDEX || n->kind == N_SLICE ||
	     (n->kind == N_CALL && n->rescall) || /* a result read out whole where it may be written (item 2) */
	     (n->kind == N_UNARY && (n->unary.op == T_STAR || n->unary.op == T_AMP))) &&
	    (!marks_exempt(t) || (n->kind == N_UNARY && n->unary.op == T_AMP)) && constify(c, t) != t)
	{ /* (&x of a C struct is x's address, not a C handle) */
		if (n->kind == N_UNARY && n->unary.op == T_AMP)
			addr_use(n->unary.operand);
		else
			mut_use(n);
	}
	else if (c->fn && t && c->ro_arg != n && n->kind == N_CALL &&
	         n->call.callee->kind == N_FIELD && n->call.callee->field.base->ty &&
	         n->call.callee->field.base->ty->kind == TY_MAP && !strcmp(n->call.callee->field.name, "get") &&
	         t->kind == TY_OPTION && !marks_exempt(t->elem) && constify(c, t->elem) != t->elem)
		mut_use(n->call.callee->field.base); /* m.get(k) of what can be written: read out as a writer */
	return t;
}

static struct type *check_expr1(struct checker *c, struct node *n, struct type *want)
{
	struct sym *y;
	struct type *t, *et;
	uint64_t v = 0; /* (a too-large literal for a decimal leaves it unset; check_int_lit ignores it then) */

	if (n->sel) /* a select arm's ch.recv() or ch.send(v): it doesn't wait or fail itself */
		return set(n, check_sel_op(c, n));
	switch (n->kind) {
	case N_INT:
		if (!int_lit_value(n->raw.text, &v) && want != &ty_decimal) /* a decimal holds 96 bits */
			cerr(c, n, E1045, "integer literal %s is too large", n->raw.text);
		return set(n, check_int_lit(c, n, v, 0, want));
	case N_CHAR:
		return set(n, check_int_lit(c, n, char_lit_value(n->raw.text), 0,
		                            want && want->kind == TY_INT ? want : &ty_u8));
	case N_FLOAT:
		if (want == &ty_decimal)
			dec_lit(c, n);
		return set(n, want && (want->kind == TY_FLOAT || want == &ty_decimal) ? want : &ty_f64);
	case N_STR:
		return set(n, &ty_string);
	case N_BOOL:
		return set(n, &ty_bool);
	case N_NONE:
		return set(n, &ty_none);
	case N_IDENT:
		y = lookup(c, n->ident.name);
		check_poison(c, y);
		if (!y) {
			if (is_c_ref(n))
				cerr(c, n, E1233, "C can only be used as C.name(...) or C { }");
			undefined(c, n, n->ident.name);
		}
		if (y->kind == SYM_TYPE)
			cerr(c, n, E1234, "type %s used as a value", y->name);
		if (y->kind == SYM_TABLE) { /* a constant table: static, read-only data */
			if (!y->type)
				cerr(c, n, E1235, "the table %s isn't known yet here (a table can't name another)", y->name);
			n->sym = y;
			return set(n, y->type);
		}
		if (y->kind == SYM_CONST) { /* replace the name by its folded literal */
			struct node *lit = copy_lit(c, y->cval), *next = n->next;
			int line = n->line, col = n->col;

			*n = *lit;
			n->next = next;
			n->line = line;
			n->col = col;
			return check_expr(c, n, y->type ? y->type : want);
		}
		if (y->kind == SYM_FN && y->gen)
			y = generic_value(c, n, y, n->ident.targs); /* f[T]: an instance */
		else if (n->ident.targs)
			cerr(c, n, E1021, "%s is not generic: it takes no type arguments", n->ident.name);
		if (y->kind == SYM_FN) { /* a function value */
			n->sym = y;
			if (!c->binding) {
				y->addr_taken = 1;
				y->decl->fn.valued = 1;
			}
			return set(n, fn_type_of(c, y->decl));
		}
		if (y->kind == SYM_BUILTIN)
			cerr(c, n, E1236, "builtin %s used as a value; call it", y->name);
		if (y->kind == SYM_MODULE)
			cerr(c, n, E1406, "module %s used as a value: name something in it, as %s.name", y->name, y->name);
		if (y->kind == SYM_VAR && y->elemof && !mkmuted("formut")) { /* for mut x in xs: x is xs[i] */
			struct node *f = y->elemof, *next = n->next, *ix = ARENA_NEW(c->a, struct node);
			int line = n->line, col = n->col;

			memset(ix, 0, sizeof *ix);
			ix->kind = N_IDENT;
			ix->line = line;
			ix->col = col;
			ix->ident.name = f->for_.idx;
			memset(n, 0, sizeof *n);
			n->kind = N_INDEX;
			n->line = line;
			n->col = col;
			n->next = next;
			n->index.base = path_copy(c, f->for_.coll, line, col);
			n->index.index = ix;
			return check_expr1(c, n, want);
		}
		n->sym = y;
		if (y->kind == SYM_VAR)
			y->reads++;
		n->copy = y->borrowed; /* a loop's map entry: each use takes it out */
		return set(n, y->ro ? roread(c, n, y->type) : y->type);
	case N_UNARY:
		return set(n, check_unary(c, n, want));
	case N_BINARY:
		return set(n, check_binary(c, n, want));
	case N_CALL: {
		int allow = c->allow_wrapped;

		c->allow_wrapped = 0;
		t = check_call(c, n);
		if (t->kind == TY_RESULT && !allow)
			cerr(c, n, E1237, "unhandled %s from %s: use or { } or ?", "result",
			     n->call.callee->kind == N_IDENT ? n->call.callee->ident.name :
			     n->call.callee->kind == N_FIELD ? n->call.callee->field.name : "call");
		return set(n, t);
	}
	case N_PROP:
		t = set(n, check_prop(c, n));
		return n->unary.operand->wty && t != &ty_void ? res_apply(c, n, t, n->unary.operand->rosrc) : t;
	case N_OR:
		t = set(n, check_or(c, n, 1, want));
		return n->or_.expr->wty && t != &ty_void ? res_apply(c, n, t, n->or_.expr->rosrc) : t;
	case N_INTERP: {
		struct node *part;

		for (part = n->interp.parts; part; part = part->next) {
			check_interp_part(c, part, check_expr(c, part, NULL));
			consume(part->kind == N_FMT ? part->fmt.expr : part);
		}
		return set(n, &ty_string);
	}
	case N_FMT:
		return set(n, check_fmt(c, n));
	case N_GROUP: /* taskgroup { } or { } / ?: its tasks' first failure */
		if (check_group(c, n) == &ty_void)
			cerr(c, n, E1238, "this taskgroup can't fail (it spawns no function returning !): it needs no or { } or ?");
		return n->ty;
	case N_SELECT: /* select { } or { } / ?: cancelled while it waits */
		if (check_select(c, n) == &ty_void)
			cerr(c, n, E1239, "this select has a default, so it never waits or fails: it needs no or { } or ?");
		return n->ty;
	case N_COND: {
		struct node *a = n->if_.then, *b = n->if_.els;
		struct type *at, *bt;
		/* handled right here (by or, ?, return): the branches may be calls
		 * giving a result, the same !T */
		int allow = c->allow_wrapped;

		a->retarm = b->retarm = is_ret(c, n);
		c->allow_wrapped = 0;
		check_cond(c, n->if_.cond);
		if (leaves(a) || leaves(b)) { /* one branch leaves: the other gives the value */
			struct node *v = leaves(a) ? b : a, *l = leaves(a) ? a : b;
			struct type *t;

			check_leaving(c, l);
			if (leaves(v))
				cerr(c, n, E1240, "an if expression needs a branch with a value (both branches leave)");
			c->allow_wrapped = allow;
			t = check_expr(c, v, want);
			c->allow_wrapped = 0;
			if (t == &ty_void || t == &ty_error)
				cerr(c, n, E1241, "the branches of an if expression need values");
			if (t == &ty_none) {
				if (!want || want->kind != TY_OPTION)
					cerr(c, v, E1242, "none alone has no type here (say which option: ?T(none), or a ?T variable)");
				t = want;
			}
			if (want && want->kind == TY_OPTION && t != want && fits(t, want)) {
				coerce(c, v, want);
				t = want;
			}
			return set(n, t);
		}
		if (is_lit(a) && !is_lit(b)) { /* a literal adapts to the other branch */
			c->allow_wrapped = allow;
			bt = check_expr(c, b, want);
			c->allow_wrapped = allow;
			at = check_expr(c, a, bt);
		} else {
			c->allow_wrapped = allow;
			at = check_expr(c, a, want);
			c->allow_wrapped = allow;
			bt = check_expr(c, b, at == &ty_none ? want : at);
		}
		c->allow_wrapped = 0;
		if (at == &ty_void || at == &ty_error || bt == &ty_void || bt == &ty_error)
			cerr(c, n, E1241, "the branches of an if expression need values");
		if (is_ret(c, n) && want && !mkmuted("retro")) { /* as a match's arms: read-only only by a name's
		                                                    view, given on as it was given (item 2, dx item 9) */
			if (!fits(at, want) && fits(decl_type(a, 0), want))
				at = want;
			if (!fits(bt, want) && fits(decl_type(b, 0), want))
				bt = want;
		}
		if (want && want->kind == TY_OPTION && at != bt && fits(at, want) && fits(bt, want)) {
			coerce(c, a, want); /* both become the ?T the context wants */
			coerce(c, b, want);
			return set(n, want);
		}
		if ((at == &ty_none) != (bt == &ty_none)) { /* one branch none: a ?T (the other's, if it is one) */
			struct type *other = at == &ty_none ? bt : at;
			struct type *ot = other->kind == TY_OPTION ? other : type_option(c->a, other);

			coerce(c, a, ot);
			coerce(c, b, ot);
			return set(n, ot);
		}
		if (fits(bt, at)) {
			coerce(c, b, at);
			return set(n, at);
		}
		if (fits(at, bt)) {
			coerce(c, a, bt);
			return set(n, bt);
		}
		if (c->fn && !mkmuted("fnjoin") && fn_join(c, at, bt))
			return set(n, fn_join(c, at, bt)); /* item 6: fn values, the join of their marks */
		cerr(c, n, E1243, "the branches of an if expression have different types, %s and %s", at->name, bt->name);
	}
	case N_ALIT:
		return set(n, check_array_lit(c, n, want));
	case N_MLIT: {
		struct node *k, *v;

		t = resolve_type(c, n->mlit.type);
		for (k = n->mlit.keys, v = n->mlit.vals; k && v; k = k->next, v = v->next) {
			struct type *kt = check_expr(c, k, t->key), *vt = check_expr(c, v, t->elem);

			if (kt != t->key)
				cerr(c, k, E1244, "map key must be %s, got %s", t->key->name, kt->name);
			if (!fits(vt, t->elem))
				cerr(c, v, E1245, "map value must be %s, got %s", t->elem->name, vt->name);
			coerce(c, v, t->elem);
		}
		return set(n, t);
	}
	case N_SLIT:
		return set(n, check_struct_lit(c, n));
	case N_MATCH: /* as an expression (aux): each arm a value of one type */
		n->ty = want;
		check_match(c, n);
		return n->ty;
	case N_INDEX:
		if (targs_by_index(c, n)) /* f[T] for a generic f: now the name, with its type argument */
			return check_expr(c, n, want);
		t = check_base(c, n->index.base);
		if (t->kind == TY_PTR && (t->elem->kind == TY_SLICE || t->elem == &ty_string)) {
			int ro = t->ro;

			t = t->elem; /* p[i] on a &[]T: (*p)[i], as p.len */
			n->index.base = wrap_unary(c, T_STAR, n->index.base, t);
			n->index.base->roplace = ro;
		}
		if (!n->index.index) { /* c[]: the cell's one slot, keyed by true (as SPEC 9.5's map with one slot) */
			struct node *k = node_new(c->a, N_BOOL, n->line, n->col);

			if (!(t->kind == TY_MAP && t->cell))
				cerr(c, n, E1246, "[] is a cell's value (c[], c[] = v); %s is indexed by %s", t->name,
				     t->kind == TY_MAP ? (t->slab ? "its handles" : "its keys") : "a position");
			k->bool_.value = 1;
			n->index.index = k;
			n->pub = 1;
		}
		if (t->kind == TY_MAP && t->cell && !n->pub)
			cerr(c, n, E1247, "a cell has no index: c[] reads %s, c[] = v writes it", t->name);
		if (t->kind == TY_MAP) {
			struct type *kt = check_expr(c, n->index.index, t->key);

			if (kt != t->key) {
				if (t->slab)
					cerr(c, n->index.index, E1248, "%s is indexed by its handles, %s; got %s", t->name,
					     t->key->name, kt->name);
				cerr(c, n->index.index, E1244, "map key must be %s, got %s", t->key->name, kt->name);
			}
			consume(n->index.index);
			n->copy = is_owned(t->elem); /* a read copies the value out (cleared for targets) */
			return set(n, ro_base(n->index.base) ? roread(c, n, t->elem) : t->elem);
		}
		if (t != &ty_string && t->kind != TY_SLICE)
			cerr(c, n, E1249, "cannot index %s", t->name);
		check_index(c, n->index.index);
		et = t == &ty_string ? &ty_u8 : t->elem;
		if (ro_base(n->index.base) || (t->kind == TY_SLICE && t->ro)) /* of a const []T too */
			et = roread(c, n, et);
		if (calm(n->index.index)) /* else the call could change the map: the whole value is copied first */
			return set(n, taken(n, n->index.base, et));
		return set(n, et);
	case N_SLICE:
		t = check_base(c, n->slice.base);
		if (t->kind == TY_PTR && (t->elem->kind == TY_SLICE || t->elem == &ty_string)) {
			int ro = t->ro;

			t = t->elem; /* p[a..b] on a &[]T: (*p)[a..b] */
			n->slice.base = wrap_unary(c, T_STAR, n->slice.base, t);
			n->slice.base->roplace = ro;
		}
		if (t != &ty_string && t->kind != TY_SLICE)
			cerr(c, n, E1250, "cannot slice %s", t->name);
		if (n->slice.lo)
			check_index(c, n->slice.lo);
		if (n->slice.hi)
			check_index(c, n->slice.hi);
		if (ro_base(n->slice.base))
			t = roread(c, n, t);
		if (calm(n->slice.lo) && calm(n->slice.hi))
			return set(n, taken(n, n->slice.base, t));
		return set(n, t);
	case N_FIELD:
		if (is_c_ref(n->field.base)) {
			y = find_cfn(c, n->field.name);
			if (!y)
				cerr(c, n, E1251, "undeclared C name C.%s; declare it with const C.%s T or fn C.%s(...)",
				     n->field.name, n->field.name, n->field.name);
			n->sym = y;
			if (y->kind == SYM_CCONST)
				return set(n, y->type);
			if (!want || want->kind != TY_CNAME || !want->sig)
				cerr(c, n, E1252, "C.%s is a function; call it, or pass it where a C callback type "
				     "(type C.name fn(...)) is expected", n->field.name);
			if (y->decl->fn.variadic || fn_type_of(c, y->decl) != want->sig)
				cerr(c, n, E1253, "C.%s has type %s, not %s (%s)", n->field.name, fn_type_of(c, y->decl)->name,
				     want->name, want->sig->name);
			return set(n, want); /* a function pointer, cast to the callback type */
		}
		if ((y = qualified(c, n))) { /* m.name */
			struct node *next = n->next, *lit;
			int line = n->line, col = n->col;

			check_poison(c, y);
			if (y->kind == SYM_TABLE) { /* m.K: a plain reference to the table */
				if (!y->type)
					cerr(c, n, E1235, "the table %s isn't known yet here (a table can't name another)", y->name);
				n->kind = N_IDENT;
				n->ident.name = y->name;
				n->ident.mod = NULL;
				n->ident.targs = NULL;
				n->sym = y;
				return set(n, y->type);
			}
			if (y->kind == SYM_CONST) {
				lit = copy_lit(c, y->cval);
				*n = *lit;
				n->next = next;
				n->line = line;
				n->col = col;
				return check_expr(c, n, y->type ? y->type : want);
			}
			if (y->kind == SYM_FN) { /* m.f as a value: becomes a plain reference */
				struct node *targs = n->field.targs;

				if (y->gen)
					y = generic_value(c, n, y, targs);
				else if (targs)
					cerr(c, n, E1021, "%s is not generic: it takes no type arguments", y->name);
				n->kind = N_IDENT;
				n->ident.name = y->name;
				n->ident.mod = NULL;
				n->ident.targs = NULL;
				n->sym = y;
				if (!c->binding) {
					y->addr_taken = 1;
					y->decl->fn.valued = 1;
				}
				return set(n, fn_type_of(c, y->decl));
			}
			cerr(c, n, y->kind == SYM_TYPE ? E1254 : E1255,
			     y->kind == SYM_TYPE ? "type %s.%s used as a value" : "%s.%s can't be used here",
			     n->field.base->ident.name, n->field.name);
		}
		if (n->field.base->kind == N_FIELD && (y = qualified(c, n->field.base)) &&
		    y->kind == SYM_TYPE && y->type->kind == TY_ENUM) { /* m.Enum.Variant */
			const struct field *f = find_variant(c, n, y->type, n->field.name, &n->aux);

			if (f->type != &ty_void)
				cerr(c, n, E1256, "%s.%s has fields: write it with {...}", y->type->name, f->name);
			n->field.base->sym = y;
			return set(n, y->type);
		}
		if (n->field.base->kind == N_IDENT && (y = lookup(c, n->field.base->ident.name)) &&
		    y->kind == SYM_TYPE && y->type->kind == TY_ENUM) { /* Enum.Variant */
			const struct field *f = find_variant(c, n, y->type, n->field.name, &n->aux);

			if (f->type != &ty_void)
				cerr(c, n, E1257, "%s.%s has fields: write %s.%s{...}", y->name, f->name, y->name, f->name);
			n->field.base->sym = y;
			return set(n, y->type);
		}
		t = check_base(c, n->field.base);
		if (t->kind == TY_PTR && t->elem->kind == TY_SLICE && strcmp(n->field.name, "len") == 0) {
			t = t->elem; /* p.len on a &[]T */
			n->field.base = wrap_unary(c, T_STAR, n->field.base, t);
		}
		if (t->kind == TY_MAP && t->cell)
			cerr(c, n, E1258, "%s has no field '%s' (get(), set(v))", t->name, n->field.name);
		if (t->kind == TY_SLICE || t->kind == TY_MAP || t->kind == TY_CHAN) {
			if (strcmp(n->field.name, "len") == 0)
				return set(n, taken(n, n->field.base, &ty_int));
			cerr(c, n, E1259, "%s has no field '%s' (only .len)", t->name, n->field.name);
		}
		if (t == &ty_string) {
			if (strcmp(n->field.name, "len") == 0)
				return set(n, taken(n, n->field.base, &ty_int));
			cerr(c, n, E1260, "string has no field '%s' (did you mean .len or .cstr()?)", n->field.name);
		}
		if (t->kind == TY_IFACE)
			cerr(c, n, E1261, "%s is a method of interface %s: call it; a method of an interface can't be a value",
			     n->field.name, t->name);
		{ /* x.m, m a method (and no field m): a method value, bind(m, x) */
			struct type *st = t->kind == TY_PTR ? t->elem : t;
			struct sym *m;

			if ((st->kind == TY_ENUM || (st->kind == TY_STRUCT && !has_field(st, n->field.name))) &&
			    !is_ptropt(t) && (m = find_method(c, st, n->field.name)))
				return set(n, check_method_value(c, n, m, st));
		}
		et = field_type(c, n, t);
		if (ro_base(n->field.base))
			et = roread(c, n, et);
		return set(n, taken(n, n->field.base, et));
	default:
		break;
	}
	cerr(c, n, E1262, "not an expression");
	return NULL; /* not reached */
}

/* ---- statements ---- */

static void check_cond(struct checker *c, struct node *e)
{
	struct type *t = check_expr(c, e, &ty_bool);

	if (t != &ty_bool)
		cerr(c, e, E1263, "condition must be bool, got %s", t->name);
}

static void check_block(struct checker *c, struct node *b)
{
	struct scope s;
	struct node *n;

	push(c, &s);
	for (n = b->block.stmts; n; n = n->next)
		if (attempt(c, check_stmt, n) && n->kind == N_LET)
			poison(c, n->let.name, SYM_VAR);
	pop(c);
}


static void check_stmt(struct checker *c, struct node *n);

/* for mut x in e, e not a variable or a field of one: { mut gxm__cK := e;
 * for mut x in gxm__cK { ... } }, so each use of x names an element again */
static int for_mut_hoist(struct checker *c, struct node *n)
{
	const struct node *q = n->for_.coll;
	struct node *let, *f, *id, *next = n->next;
	static int k;
	char buf[32];

	if (!n->for_.is_mut || !q || mkmuted("formut"))
		return 0;
	while (q->kind == N_FIELD || (q->kind == N_UNARY && q->unary.op == T_STAR))
		q = q->kind == N_FIELD ? q->field.base : q->unary.operand;
	if (q->kind == N_IDENT)
		return 0;
	snprintf(buf, sizeof buf, "gxm__c%d", ++k);
	let = ARENA_NEW(c->a, struct node);
	f = ARENA_NEW(c->a, struct node);
	id = ARENA_NEW(c->a, struct node);
	memset(let, 0, sizeof *let);
	memset(id, 0, sizeof *id);
	*f = *n;
	let->kind = N_LET;
	let->line = id->line = n->line;
	let->col = id->col = n->col;
	let->let.name = arena_strndup(c->a, buf, strlen(buf));
	let->let.value = n->for_.coll;
	let->let.is_mut = 1;
	let->let.name_col = n->col;
	id->kind = N_IDENT;
	id->ident.name = let->let.name;
	f->for_.coll = id;
	f->next = NULL;
	let->next = f;
	memset(n, 0, sizeof *n);
	n->kind = N_BLOCK;
	n->line = let->line;
	n->col = let->col;
	n->next = next;
	n->block.stmts = let;
	check_stmt(c, n);
	return 1;
}

static void check_for(struct checker *c, struct node *n)
{
	struct scope s;

	if (for_mut_hoist(c, n))
		return;
	push(c, &s);
	if (n->for_.coll) {
		struct type *ct = check_base(c, n->for_.coll), *et = NULL;
		int ro;

		if (ct->kind == TY_PTR && ct->list) { /* for x in l: over *l */
			ro = ct->ro;
			ct = ct->elem;
			n->for_.coll = wrap_unary(c, T_STAR, n->for_.coll, ct);
			n->for_.coll->roplace = ro;
		}

		struct type *it = &ty_int;

		if (ct == &ty_string)
			et = &ty_u8;
		else if (ct->kind == TY_SLICE)
			et = ct->elem;
		else if (ct->kind == TY_MAP && !ct->cell) /* for k in m (keys) / for k, v in m */
			et = n->for_.idx ? ct->elem : ct->key, it = ct->key;
		else
			cerr(c, n->for_.coll, E1264, "cannot iterate over %s (only slices, strings and maps)", ct->name);
		if (n->for_.is_mut) { /* for [i,] mut x in xs: each use of x is xs[i] (writes land in xs) */
			const struct node *q;

			if (ct->kind != TY_SLICE)
				cerr(c, n->for_.coll, E1265, "for mut loops over a slice's elements, not %s", ct->name);
			for (q = n->for_.coll; q->kind == N_FIELD || (q->kind == N_UNARY && q->unary.op == T_STAR);)
				q = q->kind == N_FIELD ? q->field.base : q->unary.operand;
			if (q->kind != N_IDENT || !q->sym || q->sym->kind != SYM_VAR)
				cerr(c, n->for_.coll, E1266, "for mut loops over a variable, or a field of one (it names the elements "
				     "again in the body)");
			if (et->kind == TY_FN)
				cerr(c, n, E1267, "for mut over functions: index them, xs[i]");
			if (!n->for_.idx) {
				static int k;
				char buf[32];

				snprintf(buf, sizeof buf, "gxm__i%d", ++k);
				n->for_.idx = arena_strndup(c->a, buf, strlen(buf));
			}
		}
		if (n->for_.idx) {
			struct sym *iy = declare(c, n, SYM_VAR, n->for_.idx, it, n);

			iy->pool = c->pool_depth;
			iy->borrowed = is_owned(it); /* a map's key: read in place (the loop keeps the entry alive) */
			n->for_.isym = iy;
		}
		n->ty = et = ro_bind(c, n->for_.coll, et, &ro);
		if (!n->for_.is_mut && c->fn && ct->kind == TY_SLICE && !ro && !mkmuted("loopro") &&
		    !mkmuted("view")) { /* (a view as the parameters' are: with them, the view mutant switches it off) */
			/* a loop's element is read-only, whatever xs is: for mut changes it */
			struct type *k = constify(c, et);

			if (k)
				n->ty = et = k;
			else
				ro = 1;
		}
		n->sym = declare(c, n, SYM_VAR, n->for_.var, et, n);
		n->sym->pool = c->pool_depth;
		n->sym->ro = ro;
		n->sym->alias = path_root(n->for_.coll);
		if (n->for_.is_mut)
			n->sym->elemof = n;
		if (ct->kind == TY_MAP)
			n->sym->borrowed = is_owned(et); /* the key (for k in m) or the value */
	} else if (n->for_.var) {
		struct node *lo = n->for_.lo, *hi = n->for_.hi;
		struct type *lt, *ht;

		if (is_lit(lo) && !is_lit(hi)) {
			ht = check_expr(c, hi, NULL);
			lt = check_expr(c, lo, ht);
		} else {
			lt = check_expr(c, lo, NULL);
			ht = check_expr(c, hi, lt);
		}
		if (lt != ht || !is_int(lt))
			cerr(c, n, E1268, "range bounds must be integers of the same type, got %s and %s",
			     lt->name, ht->name);
		n->ty = lt;
		n->sym = declare(c, n, SYM_VAR, n->for_.var, lt, n);
		n->sym->pool = c->pool_depth; /* for-in variable */
	} else if (n->for_.cond) {
		int saved = c->loops;

		c->loops = 0; /* an or { break } in the condition has no loop to leave */
		check_cond(c, n->for_.cond);
		c->loops = saved;
	}
	c->loops++;
	check_block(c, n->for_.body);
	c->loops--;
	pop(c);
}

/* The const []T or const &T a place is reached through (a[i], a[i].f,
 * s.xs[i], p.f, *p...), or NULL: nothing is written through one. A
 * writable pointer on the way ends the walk (what it points at is not part
 * of the slice). */
static const struct type *ro_path(const struct node *p)
{
	for (;;) {
		const struct node *base;

		if (p->kind == N_FIELD)
			base = p->field.base;
		else if (p->kind == N_INDEX)
			base = p->index.base;
		else if (p->kind == N_SLICE)
			base = p->slice.base;
		else if (p->kind == N_UNARY && p->unary.op == T_STAR)
			base = p->unary.operand;
		else if (p->kind == N_IDENT && p->sym && p->sym->ro) /* bound in place to what a const &T reads */
			return type_cptr(the_checker->a, p->sym->type);
		else if (p->rosrc && p->ty && !mkmuted("respath")) /* a result read-only because an argument was */
			return p->ty->kind == TY_PTR && p->ty->ro ? p->ty : type_cptr(the_checker->a, p->ty);
		else
			return NULL;
		if (base->ty && base->ty->kind == TY_PTR && base->ty->ro)
			return base->ty;
		if (!base->ty || base->ty->kind == TY_PTR)
			return NULL;
		if (p->kind != N_FIELD && base->ty->kind == TY_SLICE && base->ty->ro)
			return base->ty;
		p = base;
	}
}

/* Parser guarantees an lvalue shape; here: bindings must be mut, strings are
 * immutable. Writes through pointers are allowed, but not through a const
 * &T (nor a const []T). */
/* is n a parameter whose
 * mut means its caller sees the change (a pointer, slice, map, channel,
 * function or interface: written through), not a value only the callee's
 * copy holds? Reassigning it, or growing it, the caller wouldn't see. */
static int param_ref(const struct checker *c, const struct node *n)
{
	const struct type *t;

	if (n->kind != N_IDENT || !n->sym || n->sym->kind != SYM_VAR || !n->sym->decl ||
	    n->sym->decl->kind != N_PARAM || !c->fn || mkmuted("paramref"))
		return 0;
	t = n->sym->decl->ty;
	if (t && t->kind == TY_OPTION)
		t = t->elem;
	return t && (t->kind == TY_PTR || t->kind == TY_SLICE || t->kind == TY_MAP || t->kind == TY_CHAN ||
	             t->kind == TY_FN || t->kind == TY_IFACE);
}

static void check_assignable(struct checker *c, const struct node *lhs, const struct node *at, int map_ok)
{
	const struct node *target = lhs;
	int fields = 1; /* only fields between the target and this node */
	const struct type *ro = ro_path(lhs);

	if (param_ref(c, lhs) && at->kind != N_CALL) /* (xs.sort(): in place, seen) */
		cerr(c, at, E1269, "'%s' is a parameter: reassigned, its caller doesn't see it (mut on it means the caller sees "
		     "what is written through it); copy it into a local to change it: mut %s2 := %s", lhs->sym->name,
		     lhs->sym->name, lhs->sym->name);

	{ /* written through a reference (a pointer, a slice's or map's element): a writer of what it reaches;
	   * x = v and x.f = v of a struct value change x alone (modified, below) */
		const struct node *q = lhs;
		int shared = 0; /* through a slice's elements: memory others may share */

		for (;;) {
			if (q->kind == N_FIELD && q->field.base->ty && q->field.base->ty->kind != TY_PTR) {
				q = q->field.base;
			} else if ((q->kind == N_INDEX && q->index.base->ty && q->index.base->ty->kind == TY_SLICE) ||
			           (q->kind == N_SLICE && q->slice.base->ty && q->slice.base->ty->kind == TY_SLICE)) {
				shared = 1;
				q = q->kind == N_INDEX ? q->index.base : q->slice.base;
			} else {
				break;
			}
		}
		if (q->kind == N_IDENT && q->sym && !mkmuted("use"))
			q->sym->modified = 1; /* x = v, x++, x.f = v, xs[i] = v: the binding's own mut is needed */
		if (shared || q->kind != N_IDENT)
			mut_use(lhs);
	}
	if (ro)
		marks_note(c, lhs);
	if (ro && ro->kind == TY_PTR)
		cerr(c, at, E1270, "cannot write through %s%s", ro->name, rosfx(ro));
	if (ro)
		cerr(c, at, E1271, "cannot write through %s%s; copy it with .clone() to change it", ro->name, rosfx(ro));

	/* walk down field/index/slice paths; a pointer on the way makes the place writable */
	for (;;) {
		const struct node *base;
		struct type *bt;

		if (lhs->kind == N_INDEX && lhs->index.base->ty->kind == TY_MAP) {
			/* m[k] = v, and (milestone 18) m[k].f = v for a field the map doesn't own:
			 * written in place, after v (no pointer into the table is held while v runs) */
			const char *what = lhs->index.base->ty->slab ? "slab" : "map";
			const char *place = lhs->index.base->ty->slab ? "s[id]" : "m[k]";

			if (map_ok && fields && lhs != target && is_owned(target->ty))
				cerr(c, at, E1272, "can't assign %s in place: the %s owns its strings and slices; copy the "
				     "value out, change it, and store it back (v := %s ... %s = v)", target->ty->name, what,
				     place, place);
			if (!(map_ok && (lhs == target || fields)))
				cerr(c, at, E1273, "can't change a %s value in place; copy it out, change it, and store it back "
				     "(v := %s ... %s = v)", what, place, place);
			((struct node *)lhs)->copy = 0; /* a target, not a copied-out read */
			return;
		}
		if (lhs->kind != N_FIELD)
			fields = 0;
		if (lhs->kind == N_FIELD && lhs->sym && lhs->sym->kind == SYM_CCONST)
			cerr(c, at, E1274, "cannot assign to the C constant C.%s", lhs->field.name);
		if (lhs->kind == N_FIELD && lhs->field.base->ty &&
		    (lhs->field.base->ty->kind == TY_CNAME ||
		     (lhs->field.base->ty->kind == TY_PTR && lhs->field.base->ty->elem->kind == TY_CNAME)))
			cerr(c, at, E1275, "fields of C structs are read-only (write them in a C block)");
		if (lhs->kind == N_FIELD && !lhs->field.base->ty)
			cerr(c, at, E1276, "cannot assign to %s.%s", lhs->field.base->ident.name, lhs->field.name);
		if (lhs->kind == N_FIELD)
			base = lhs->field.base;
		else if (lhs->kind == N_INDEX)
			base = lhs->index.base;
		else if (lhs->kind == N_SLICE)
			base = lhs->slice.base;
		else
			break;
		bt = base->ty;
		if (bt == &ty_string) {
			if (lhs->kind == N_FIELD)
				cerr(c, at, E1277, "cannot assign to a string's length");
			cerr(c, at, E1278, "strings are immutable; build a new one instead");
		}
		if (bt->kind == TY_PTR || bt->kind == TY_MAP)
			return; /* through a pointer, or into a map (a reference, like a pointer) */
		if (bt->kind == TY_SLICE && lhs->kind == N_INDEX)
			return; /* a slice's element: shared, like a pointer's (read-only ones refused above) */
		lhs = base;
	}
	if (lhs->kind == N_IDENT && !lhs->sym->is_mut &&
	    !(lhs == target && lhs->ty && lhs->ty->kind == TY_SLICE && at->kind == N_CALL &&
	      at->call.callee->kind == N_FIELD && strcmp(at->call.callee->field.name, "sort") == 0))
		/* (xs.sort() writes the elements, as xs[i] = v does) */
		decl_note(c, lhs->sym), cerr(c, at, E1279, "cannot assign to immutable '%s'; declare it with mut", lhs->sym->name);
	if (lhs->kind != N_IDENT && !(lhs->kind == N_UNARY && lhs->unary.op == T_STAR))
		cerr(c, at, E1280, "cannot assign to part of a temporary value");
}

/* A match pattern on a non-enum: a literal, a folded const, or a C constant. */
static int is_const_pat(const struct node *p)
{
	return is_lit(p) || p->kind == N_STR || p->kind == N_BOOL ||
	       (p->kind == N_FIELD && p->sym && p->sym->kind == SYM_CCONST);
}

static int same_pat(struct checker *c, const struct node *a, const struct node *b)
{
	struct cval x, y;

	if (a->kind == N_FIELD || b->kind == N_FIELD)
		return a->kind == N_FIELD && b->kind == N_FIELD && strcmp(a->field.name, b->field.name) == 0;
	fold(c, a, &x);
	fold(c, b, &y);
	if (x.k != y.k)
		return 0;
	switch (x.k) {
	case CK_INT:   return x.i == y.i;
	case CK_BOOL:  return x.b == y.b;
	default:       return strcmp(x.s, y.s) == 0; /* CK_STR, CK_BIG: as written */
	}
}

/* match x { pat, pat { } ... else { } }: enums by variant (Name or Name(v),
 * which binds the payload), integers/strings/bools by constant. Every case
 * must be covered: all variants (or both bools), or an else arm. */
static int is_lit(const struct node *n);

/* An arm that leaves (see leaves): checked as the statement it is */
static void check_leaving(struct checker *c, struct node *n)
{
	if (n->kind == N_CALL)
		check_expr(c, n, NULL); /* panic(...), exit(...) */
	else
		check_stmt(c, n);
}

/* A match expression's arm: checked as an expression (in the arm's scope,
 * with its binding); literals and none wait (they adapt to the others);
 * an arm that leaves gives no value. */
static struct type *check_arm_value(struct checker *c, struct node *body, struct type *want, int allow)
{
	struct type *t;

	if (leaves(body)) {
		check_leaving(c, body);
		return NULL;
	}
	if (is_lit(body) || body->kind == N_NONE)
		return NULL;
	c->allow_wrapped = allow;
	t = check_expr(c, body, want);
	c->allow_wrapped = 0;
	if (t == &ty_void || t == &ty_error)
		cerr(c, body, E1281, "the arms of a match expression need values");
	return t;
}

static void check_match(struct checker *c, struct node *n)
{
	int allow = c->allow_wrapped; /* a match expression's arms may give the same !T, handled outside */
	struct type *t = (c->allow_wrapped = 0, check_base(c, n->match.expr)), *vt = NULL, *at;
	struct node *arm, *p, *a2, *q;
	int is_enum = t->kind == TY_ENUM, has_else = 0, nvar = 0, i, bools = 0;
	const struct field *f;
	char *seen;

	if (!is_enum && t->kind != TY_INT && t != &ty_string && t != &ty_bool)
		cerr(c, n->match.expr, E1282, "cannot match on %s (only enums, integers, strings and bools)", t->name);
	for (f = is_enum ? t->fields : NULL; f; f = f->next)
		nvar++;
	seen = arena_alloc(c->a, (size_t)nvar + 1);
	for (arm = n->match.arms; arm; arm = arm->next) {
		struct scope sc;

		if (has_else)
			cerr(c, arm, E1283, "the else arm must be the last one");
		has_else = arm->arm.is_else;
		push(c, &sc);
		for (p = arm->arm.pats; p; p = p->next) {
			if (is_enum) {
				const char *vn;
				struct node *bind = NULL;

				if (p->kind == N_IDENT) {
					vn = p->ident.name;
				} else if (p->kind == N_CALL && p->call.callee->kind == N_IDENT && p->call.args &&
				           !p->call.args->next && p->call.args->kind == N_IDENT) {
					vn = p->call.callee->ident.name;
					bind = p->call.args;
				} else {
					cerr(c, p, E1284, "expected a variant of %s: Name, or Name(v) to bind its fields", t->name);
				}
				f = find_variant(c, p, t, vn, &p->aux);
				if (seen[p->aux])
					cerr(c, p, E1285, "variant %s is matched twice", vn);
				seen[p->aux] = 1;
				if (bind) {
					if (f->type == &ty_void)
						cerr(c, bind, E1286, "%s.%s has no fields to bind", t->name, vn);
					if (arm->arm.pats->next)
						cerr(c, bind, E1287, "a binding needs an arm of its own: %s(%s) { ... }", vn, bind->ident.name);
					int ro;

					arm->ty = ro_bind(c, n->match.expr, f->type, &ro);
					arm->sym = declare(c, bind, SYM_VAR, bind->ident.name, arm->ty, bind);
					arm->sym->pool = c->pool_depth;
					arm->sym->ro = ro;
					arm->sym->alias = path_root(n->match.expr);
				}
				continue;
			}
			{
				struct type *pt = check_expr(c, p, t);

				if (pt != t)
					cerr(c, p, E1288, "pattern must be %s, got %s", t->name, pt->name);
				if (!is_const_pat(p))
					cerr(c, p, E1289, "a match pattern must be a constant (a literal, const or C constant)");
				for (a2 = n->match.arms; a2 != arm->next; a2 = a2->next) /* earlier patterns only */
					for (q = a2->arm.pats; q && q != p; q = q->next)
						if (same_pat(c, q, p))
							cerr(c, p, E1290, "this pattern is matched twice");
				if (p->kind == N_BOOL)
					bools |= p->bool_.value ? 2 : 1;
			}
		}
		if (!n->aux) {
			check_block(c, arm->arm.body);
		} else if ((arm->arm.body->retarm = is_ret(c, n)),
		           (at = check_arm_value(c, arm->arm.body, vt ? vt : n->ty, allow))) {
			/* as an if expression: one type, a none arm makes it ?T */
			if (is_ret(c, n) && n->ty && !fits(at, n->ty) && !mkmuted("retro") && fits(decl_type(arm->arm.body, 0), n->ty))
				at = n->ty; /* read-only only by a name's view: given on as it was given, as a return's value is (item 2) */
			if (n->ty && !fits(at, n->ty) && !(is_wrapped(at) && at->elem == n->ty))
				cerr(c, arm->arm.body, E1291, "this arm is %s, but %s is wanted here", at->name, n->ty->name);
			if (!vt || at == vt || fits(at, vt))
				vt = vt ? vt : at;
			else if (fits(vt, at))
				vt = at;
			else if (c->fn && !mkmuted("fnjoin") && fn_join(c, vt, at))
				vt = fn_join(c, vt, at); /* item 6: fn values, the join of their marks */
			else
				cerr(c, arm->arm.body, E1292, "the arms of a match expression have different types, %s and %s",
				     vt->name, at->name);
		}
		pop(c);
	}
	if (n->aux) { /* the literals and nones, then every arm as the one type */
		int none = 0;

		for (arm = n->match.arms; arm; arm = arm->next) {
			struct node *b = arm->arm.body;

			if (b->kind == N_NONE) {
				none = 1;
			} else if (is_lit(b)) {
				at = check_expr(c, b, vt ? vt : n->ty);
				if (!vt)
					vt = at;
				else if (!fits(at, vt))
					cerr(c, b, E1292, "the arms of a match expression have different types, %s and %s", vt->name,
					     at->name);
			}
		}
		if (!vt)
			cerr(c, n, E1293, "a match expression needs an arm with a value (not only none, nor only arms that leave)");
		if (none && vt->kind != TY_OPTION)
			vt = type_option(c->a, vt);
		for (arm = n->match.arms; arm; arm = arm->next) {
			if (leaves(arm->arm.body))
				continue; /* no value to convert */
			if (arm->arm.body->kind == N_NONE)
				check_expr(c, arm->arm.body, NULL);
			coerce(c, arm->arm.body, vt); /* T or none as the ?T */
		}
		n->ty = vt;
	}
	if (has_else)
		return;
	if (is_enum) {
		for (f = t->fields, i = 0; f; f = f->next, i++)
			if (!seen[i])
				cerr(c, n, E1294, "match on %s doesn't cover %s (add it, or an else arm)", t->name, f->name);
	} else if (!(t == &ty_bool && bools == 3)) {
		cerr(c, n, E1295, "match on %s needs an else arm", t->name);
	}
}

/* return [v]: in !T/?T functions, v may be a T (success), error(...) or none. */
static void check_return(struct checker *c, struct node *n)
{
	struct type *r = c->ret, *want, *t;
	int wrapped = is_wrapped(r);

	want = wrapped ? r->elem : r;
	if (!n->return_.value) {
		if (want != &ty_void)
			cerr(c, n, E1296, "missing return value (function returns %s)", r->name);
		return;
	}
	c->ret_value = n->return_.value;
	if (wrapped && (n->return_.value->kind == N_CALL || n->return_.value->kind == N_COND ||
	                (n->return_.value->kind == N_MATCH && n->return_.value->aux))) {
		/* return f(), return if c { f() } else { g() }, return match: their own !T / ?T, passed on */
		c->allow_wrapped = 1;
		t = check_expr(c, n->return_.value, want == &ty_void ? NULL : want);
		c->allow_wrapped = 0;
		if (t == r)
			return;
		if (is_wrapped(t) && t != want) /* in a !?T function, a ?T is the value itself */
			cerr(c, n->return_.value, E1297, "cannot return %s from a function returning %s; handle it with ? or or { }",
			     t->name, r->name);
	} else {
		t = check_expr(c, n->return_.value, want == &ty_void ? NULL : want);
	}
	if (t == r && r->kind == TY_OPTION)
		return; /* a ?T value, returned as it is */
	if (t == &ty_error) {
		if (r->kind != TY_RESULT)
			cerr(c, n->return_.value, E1298, "error(...) can only be returned from a function returning !T");
		return;
	}
	if (t == &ty_none && r->kind == TY_OPTION)
		return;
	if (t == &ty_none && !(want && want->kind == TY_OPTION)) /* !?T: none is a value, wrapped below */
		cerr(c, n->return_.value, E1299, "none can only be returned from a function returning ?T or !?T");
	if (want == &ty_void) {
		if (wrapped)
			cerr(c, n->return_.value, E1300, "function returns %s; return error(...) or nothing", r->name);
		cerr(c, n->return_.value, E1301, "function %s has no return type but returns a value (%s)", c->fn && c->fn->fn.name ? c->fn->fn.name : "here", t->name);
	}
	if (!fits(t, want) && c->fn && !mkmuted("retro") && fits(decl_type(n->return_.value, 0), want))
		t = want; /* read-only only by a name's view: given on as it was given (item 2) */
	if (!fits(t, want))
		iface_hint(c, n->return_.value, t, want);
	if (!fits(t, want)) {
		marks_note(c, n->return_.value);
		cerr(c, n->return_.value, E1302, "cannot return %s from function returning %s", t->name, r->name);
	}
	coerce(c, n->return_.value, want);
}

/* the variable &x, &x.f... points at, or NULL */
const struct sym *addr_root(const struct node *a)
{
	if (a->kind != N_UNARY || a->unary.op != T_AMP)
		return NULL;
	for (a = a->unary.operand; a->kind == N_FIELD && a->field.base->ty && a->field.base->ty->kind != TY_PTR;)
		a = a->field.base;
	return a->kind == N_IDENT && a->sym && a->sym->kind == SYM_VAR ? a->sym : NULL;
}

/* a select arm's channel operation: ch.recv() ?T (none: closed), or
 * ch.send(v); select itself waits, fails, and turns the arms */
static struct type *check_sel_op(struct checker *c, struct node *n)
{
	struct node *callee = n->call.callee, *a;
	struct type *bt;
	const char *m = callee->field.name;
	int nargs = 0;

	for (a = n->call.args; a; a = a->next)
		nargs++;
	uses_tasks = 1;
	bt = check_expr(c, callee->field.base, NULL);
	if (bt->kind != TY_CHAN)
		cerr(c, callee->field.base, E1303, "a select arm sends to or receives from a channel, not %s", bt->name);
	if (m[0] == 'r') {
		if (nargs)
			cerr(c, n, E1304, "recv() takes no arguments; got %d", nargs_of(n));
		return type_option(c->a, bt->elem);
	}
	if (nargs != 1)
		cerr(c, n, E1187, "send() takes one value");
	check_arg(c, n->call.args, bt->elem, "", "send");
	return &ty_void;
}

/* select { arms }: ! (fails when the task is cancelled) unless it has a
 * default; v := ch.recv() becomes the first statement of its arm's body */
static struct type *check_select(struct checker *c, struct node *n)
{
	struct node *arm;
	int ops = 0, dflt = 0, after = 0;

	uses_tasks = 1;
	for (arm = n->match.arms; arm; arm = arm->next) {
		struct node *op = arm->arm.pats, *call;

		if (arm->arm.is_else == 1) {
			if (dflt++)
				cerr(c, arm, E1305, "a select has one default");
			continue;
		}
		if (arm->arm.is_else == 2) {
			if (after++)
				cerr(c, arm, E1306, "a select has one after");
			check_arg(c, op, &ty_i64, "", "after");
			continue;
		}
		call = op->kind == N_LET ? op->let.value : op;
		if (!call || call->kind != N_CALL || call->call.callee->kind != N_FIELD ||
		    (strcmp(call->call.callee->field.name, "recv") != 0 && strcmp(call->call.callee->field.name, "send") != 0))
			cerr(c, op, E1307, "a select arm is ch.recv(), v := ch.recv(), ch.send(v), after ms or default");
		if (op->kind == N_LET && call->call.callee->field.name[0] == 's')
			cerr(c, op, E1308, "send() gives no value: ch.send(v) { ... }");
		call->sel = ++ops;
		if (op->kind == N_LET) {
			if (!arm->aux) { /* v := ch.recv() opens the arm's body (once: generics check twice) */
				struct node *b = node_new(c->a, N_LET, op->line, op->col);

				b->let = op->let;
				b->next = arm->arm.body->block.stmts;
				arm->arm.body->block.stmts = b;
				arm->aux = 1;
			}
		} else {
			check_expr(c, call, NULL);
		}
	}
	if (!ops && !after)
		cerr(c, n, E1309, "a select needs an arm that waits: ch.recv(), ch.send(v) or after ms");
	if (dflt && after)
		cerr(c, n, E1310, "a select with a default never waits, so after has nothing to time");
	for (arm = n->match.arms; arm; arm = arm->next)
		check_block(c, arm->arm.body);
	n->ty = dflt ? &ty_void : type_result(c->a, &ty_void);
	return n->ty;
}

/* taskgroup { }: ! when it spawns a function that may fail (its first
 * failure cancels the rest and is the group's), else void */
static struct type *check_group(struct checker *c, struct node *n)
{
	int saved = c->group_pool;
	struct node *outer = c->group;

	int timed = 0;

	if (n->pool_.timeout) { /* taskgroup(timeout, grace): milliseconds; 0: none */
		check_arg(c, n->pool_.timeout, &ty_i64, "", "taskgroup");
		timed = n->pool_.timeout->kind != N_INT || strcmp(n->pool_.timeout->raw.text, "0") != 0;
	}
	if (n->pool_.grace)
		check_arg(c, n->pool_.grace, &ty_i64, "", "taskgroup");
	c->groups++;
	c->group_pool = c->pool_depth;
	c->group = n;
	n->ty = timed ? type_result(c->a, &ty_void) : &ty_void; /* a timeout fails it with TimedOut */
	check_block(c, n->pool_.body);
	c->group = outer;
	c->group_pool = saved;
	c->groups--;
	uses_tasks = 1;
	return n->ty;
}

/* spawn f(args): a call of a G function or method returning nothing,
 * inside a group, which waits for the task. The escape walk checks it as a
 * call in a new pool where the group is (n->aux: the group's pool depth). */
static void check_spawn(struct checker *c, struct node *n)
{
	struct node *call = n->defer_.body, *a;
	const struct sym *y, *v;
	struct type *t;

	if (!c->groups)
		cerr(c, n, E1311, "spawn outside a taskgroup: a task belongs to a taskgroup { } that waits for it");
	if (c->in_defer)
		cerr(c, n, E1312, "cannot spawn in a deferred statement");
	if (call->kind != N_CALL)
		cerr(c, n, E1313, "spawn takes a call: spawn f(args)");
	c->allow_wrapped = 1; /* a result is reported below, as one with nowhere to go */
	t = check_expr(c, call, NULL);
	y = call->call.callee->sym;
	if (!y || y->kind != SYM_FN || !y->decl || y->decl->kind != N_FN)
		cerr(c, call, E1314, "spawn takes a call of a G function or method");
	if (t->kind == TY_RESULT && t->elem == &ty_void) /* may fail: its taskgroup is a result */
		c->group->ty = t;
	else if (t != &ty_void)
		cerr(c, call, E1315, "a spawned function returns nothing or ! (a task's value has nowhere to go): %s returns %s",
		     y->name, t->name);
	if (y->decl->fn.recv && (v = addr_root(call->call.callee->field.base)) && v->group >= c->groups)
		cerr(c, call->call.callee->field.base, E1316, "'%s' is declared inside the taskgroup, so the task could outlive it",
		     v->name);
	for (a = call->call.args; a; a = a->next)
		if (a->kind == N_UNARY && a->unary.elem)
			cerr(c, a, E1317, "a slice element's address can't be given to a task: the slice may grow while it runs");
	for (a = call->call.args; a; a = a->next)
		if ((v = addr_root(a)) && v->group >= c->groups)
			cerr(c, a, E1316, "'%s' is declared inside the taskgroup, so the task could outlive it", v->name);
	y->decl->fn.spawned = 1;
	n->aux = c->group_pool;
	uses_tasks = 1;
}

static void check_stmt(struct checker *c, struct node *n)
{
	struct type *t, *rt;

	switch (n->kind) {
	case N_LET: {
		int ro = 0;

		/* immutable: x may be bound to what is read through a const &T, in place */
		c->let_init = n->let.is_mut ? NULL : n->let.value; /* a mut copy may share what it reads: a use */
		t = n->let.is_mut ? check_expr(c, n->let.value, NULL) : check_base(c, n->let.value);
		c->let_init = NULL;
		if (t == &ty_void)
			cerr(c, n->let.value, E1318, "expression has no value");
		if (t == &ty_none)
			cerr(c, n->let.value, E1319, "none needs a type here, e.g. ?int(none)");
		if (!n->let.is_mut)
			t = ro_bind(c, n->let.value, t, &ro);
		else if (t->kind == TY_FN && join_of(n) && fits(t, join_of(n)))
			t = join_of(n); /* item 6: a value given to it later has more marks */
		n->ty = t;
		n->sym = declare(c, n, SYM_VAR, n->let.name, t, n);
		n->sym->is_mut = n->let.is_mut;
		n->sym->ro = ro;
		n->sym->alias = path_root(n->let.value);
		n->sym->pool = c->pool_depth;
		if (c->fn) { /* for the warning that a mut isn't needed */
			if (nlets == caplets) {
				caplets = caplets ? caplets * 2 : 256;
				let_list = realloc(let_list, (size_t)caplets * sizeof *let_list);
				let_fn = (const struct node **)realloc((void *)let_fn, (size_t)caplets * sizeof *let_fn);
				if (!let_list || !let_fn)
					die("out of memory");
			}
			let_list[nlets] = n;
			let_fn[nlets++] = c->fn;
		}
		n->sym->fresh = n->let.value->kind == N_ALIT || n->let.value->kind == N_MLIT ||
		                (n->let.value->kind == N_CALL && !n->let.value->call.callee->sym &&
		                 n->let.value->call.callee->kind == N_FIELD &&
		                 (strcmp(n->let.value->call.callee->field.name, "list") == 0 || /* xs.list() */
		                  strcmp(n->let.value->call.callee->field.name, "clone") == 0)) || /* a copy, here */
		                (n->let.value->kind == N_UNARY && n->let.value->unary.op == T_AMP &&
		                 n->let.value->unary.operand->kind != N_IDENT);
		borrow_let(n);
		/* stage C: a new value bound without mut (a call's result, a literal, &T{...}) is
		 * read-only; a name for part of something (x := q, p.f, xs[i], m[k], &y) has the view of what it
		 * names, as for x in xs, if x := ... and a match's bindings do */
		if (c->fn && !n->let.is_mut && !ro && !n->sym->alias &&
		    !mkmuted("local") && !marks_exempt(t)) {
			struct type *k = constify(c, t);

			if (k)
				n->ty = n->sym->type = k;
			else
				n->sym->ro = 1;
		}
		return;
	}
	case N_ASSIGN:
		t = check_base(c, n->bin.lhs); /* a target: written, not read out */
		if (list_place(n->bin.lhs))
			cerr(c, n, E1320, "a list's elements are changed by its methods, not replaced by a view: clear() and "
			     "extend(xs), or assign a new list to %s", n->bin.lhs->unary.operand->kind == N_IDENT ?
			     n->bin.lhs->unary.operand->ident.name : "it");
		check_assignable(c, n->bin.lhs, n, 1);
		if (n->bin.op == T_ASSIGN && n->bin.lhs->kind == N_IDENT) {
			n->bin.lhs->sym->reassigned = 1;
			n->bin.lhs->sym->reads--; /* a write, not a read */
		}
		if (n->bin.op == T_SHL_ASSIGN || n->bin.op == T_SHR_ASSIGN) {
			rt = check_expr(c, n->bin.rhs, NULL);
			if (!is_int(t) || !is_int(rt))
				cerr(c, n, E1072, "shift needs integer operands, got %s and %s", t->name, rt->name);
		} else {
			rt = check_expr(c, n->bin.rhs, t);
			if (!fits(rt, t) && n->bin.op == T_ASSIGN && n->bin.lhs->kind == N_IDENT && n->bin.lhs->sym &&
			    n->bin.lhs->sym->decl && n->bin.lhs->sym->decl->kind == N_LET && c->fn &&
			    !mkmuted("fnjoin")) { /* item 6: the local takes the join; checked again with it from the start */
				struct type *j = fn_join(c, t, rt);

				if (j) {
					join_add(n->bin.lhs->sym->decl, j);
					c->join_retry = 1;
					n->bin.lhs->sym->type = t = j;
				}
			}
			if (!fits(rt, t))
				iface_hint(c, n->bin.rhs, rt, t);
			if (!fits(rt, t))
				cerr(c, n->bin.rhs, E1321, "cannot assign %s to %s", rt->name, t->name);
			coerce(c, n->bin.rhs, t);
			if ((n->bin.op == T_ASSIGN && n->bin.lhs->kind == N_INDEX && n->bin.lhs->index.base->ty->kind == TY_MAP) ||
			    (n->bin.op == T_ADD_ASSIGN && t == &ty_string))
				consume(n->bin.rhs); /* m[k] = v copies v in; s += t copies t */
		}
		if ((n->bin.op == T_AND_ASSIGN || n->bin.op == T_OR_ASSIGN || n->bin.op == T_XOR_ASSIGN) && !is_int(t))
			cerr(c, n, E1073, "operator %s needs integers, got %s", tok_text(n->bin.op), t->name);
		if (n->bin.op == T_MOD_ASSIGN && !is_int(t))
			cerr(c, n, E1322, "operator %%= needs integers, got %s", t->name);
		if ((n->bin.op == T_ADDW_ASSIGN || n->bin.op == T_SUBW_ASSIGN || n->bin.op == T_MULW_ASSIGN) && !is_int(t))
			cerr(c, n, E1073, "operator %s needs integers, got %s", tok_text(n->bin.op), t->name);
		if (n->bin.op != T_ASSIGN && !is_num(t) && !(n->bin.op == T_ADD_ASSIGN && t == &ty_string))
			cerr(c, n, E1074, "operator %s needs numbers, got %s", tok_text(n->bin.op), t->name);
		n->ty = t;
		return;
	case N_INCDEC:
		t = check_base(c, n->unary.operand);
		check_assignable(c, n->unary.operand, n, 1);
		if (!is_int(t))
			cerr(c, n, E1323, "operator %s needs an integer, got %s", tok_text(n->unary.op), t->name);
		n->ty = t;
		return;
	case N_IF:
		if (n->if_.bind) { /* if v := opt { }: v, opt's value, only in the first block */
			struct node *b = n->if_.bind;
			struct scope sc;

			int ro;

			t = check_base(c, n->if_.cond);
			if (t->kind != TY_OPTION)
				cerr(c, n->if_.cond, E1324, "if %s := ... needs an option (?T), got %s%s", b->let.name, t->name,
				     t->kind == TY_RESULT ? " (handle the error first: f() or { ... })" : "");
			push(c, &sc);
			b->ty = ro_bind(c, n->if_.cond, t->elem, &ro);
			b->sym = declare(c, b, SYM_VAR, b->let.name, b->ty, b);
			b->sym->pool = c->pool_depth;
			b->sym->ro = ro;
			b->sym->alias = path_root(n->if_.cond);
			check_block(c, n->if_.then);
			pop(c);
		} else {
			check_cond(c, n->if_.cond);
			check_block(c, n->if_.then);
		}
		if (n->if_.els) {
			if (n->if_.els->kind == N_IF)
				check_stmt(c, n->if_.els);
			else
				check_block(c, n->if_.els);
		}
		return;
	case N_FOR:
		check_for(c, n);
		return;
	case N_MATCH:
		check_match(c, n);
		return;
	case N_RETURN:
		if (c->in_defer)
			cerr(c, n, E1325, "cannot return from a deferred statement");
		check_return(c, n);
		return;
	case N_BREAK:
	case N_CONTINUE:
		if (c->loops == 0)
			cerr(c, n, E1326, "%s outside a loop", n->kind == N_BREAK ? "break" : "continue");
		if (c->in_defer && c->loops == c->loop_base)
			cerr(c, n, E1327, "cannot %s out of a deferred statement", n->kind == N_BREAK ? "break" : "continue");
		return;
	case N_POOL:
		c->pool_depth++;
		check_block(c, n->pool_.body);
		c->pool_depth--;
		return;
	case N_SELECT:
		if (check_select(c, n) != &ty_void)
			cerr(c, n, E1328, "this select waits, so it fails when the task is cancelled: "
			     "handle it (select { ... } or { ... }, or ? after it)");
		return;
	case N_GROUP:
		if (check_group(c, n) != &ty_void)
			cerr(c, n, E1329, "%s: handle it (taskgroup { ... } or { ... }, or ? after it)",
			     n->pool_.timeout && (n->pool_.timeout->kind != N_INT || strcmp(n->pool_.timeout->raw.text, "0") != 0)
			         ? "this taskgroup has a timeout, so it fails when the time runs out (TimedOut)"
			         : "this taskgroup spawns functions that may fail, so it fails with the first failure");
		return;
	case N_SPAWN:
		check_spawn(c, n);
		return;
	case N_DEFER: {
		int saved = c->loop_base;

		if (n->defer_.body->kind == N_LET)
			cerr(c, n, E1330, "defer takes a statement or a block, not a declaration");
		if (n->defer_.body->kind == N_DEFER)
			cerr(c, n, E1331, "defer cannot directly defer another defer");
		c->in_defer++;
		c->loop_base = c->loops;
		check_stmt(c, n->defer_.body);
		c->loop_base = saved;
		c->in_defer--;
		return;
	}
	case N_BLOCK:
		check_block(c, n);
		return;
	case N_CALL:
		if (n->call.callee->kind == N_FIELD && strcmp(n->call.callee->field.name, "set") == 0 && n->call.args &&
		    !n->call.args->next && !is_c_ref(n->call.callee->field.base) && !qualified(c, n->call.callee)) {
			struct type *bt = check_base(c, n->call.callee->field.base);

			if (bt->kind == TY_MAP && bt->cell) { /* c.set(v): refused since 0.23.0, checked as c[] = v */
				cerr(c, n->call.callee, E1332, "a cell is written with c[] = v (set(v) went in 0.23.0)");
				struct node *ix = node_new(c->a, N_INDEX, n->line, n->col), *k = node_new(c->a, N_BOOL, n->line, n->col),
				            *v = n->call.args;

				k->bool_.value = 1;
				ix->index.base = n->call.callee->field.base;
				ix->index.index = k;
				ix->pub = 1;
				n->kind = N_ASSIGN;
				n->bin.op = T_ASSIGN;
				n->bin.lhs = ix;
				n->bin.rhs = v;
				check_stmt(c, n);
				return;
			}
		}
		if (check_expr(c, n, NULL) == type_error_value(c->a) && n->kind == N_CALL && n->call.callee->sym &&
		    n->call.callee->sym->kind == SYM_BUILTIN && strcmp(n->call.callee->sym->name, "error") == 0)
			cerr(c, n, E1333, "error(...) does nothing here; return it");
		return;
	case N_PROP:
	case N_OR:
		if (n->kind == N_OR)
			n->ty = check_or(c, n, 0, NULL); /* statement: the value is discarded */
		else
			check_expr(c, n, NULL);
		return;
	default:
		break;
	}
	cerr(c, n, E1334, "not a statement");
}

/* ---- terminating statements (Go's rule, simplified) ---- */

static int has_break(const struct node *n);

static int any_break(const struct node *n)
{
	for (; n; n = n->next)
		if (has_break(n))
			return 1;
	return 0;
}

/* A break that targets the enclosing loop: in statements, blocks (pools,
 * groups, match arms) and or { } blocks inside expressions; nested loops
 * own their breaks. */
static int has_break(const struct node *n)
{
	if (!n)
		return 0;
	switch (n->kind) {
	case N_BREAK:
		return 1;
	case N_BLOCK:
		return any_break(n->block.stmts);
	case N_IF:
	case N_COND:
		return has_break(n->if_.cond) || has_break(n->if_.then) || has_break(n->if_.els);
	case N_MATCH:
		return has_break(n->match.expr) || any_break(n->match.arms);
	case N_SELECT:
		return any_break(n->match.arms);
	case N_ARM:
		return has_break(n->arm.body);
	case N_POOL:
	case N_GROUP:
		return has_break(n->pool_.body);
	case N_LET:
		return has_break(n->let.value);
	case N_RETURN:
		return has_break(n->return_.value);
	case N_ASSIGN:
	case N_BINARY:
		return has_break(n->bin.lhs) || has_break(n->bin.rhs);
	case N_INCDEC:
	case N_UNARY:
	case N_PROP:
	case N_WRAP:
	case N_PCAST:
		return has_break(n->unary.operand);
	case N_CALL:
		return has_break(n->call.callee) || any_break(n->call.args);
	case N_INDEX:
		return has_break(n->index.base) || has_break(n->index.index);
	case N_SLICE:
		return has_break(n->slice.base) || has_break(n->slice.lo) || has_break(n->slice.hi);
	case N_FIELD:
		return has_break(n->field.base);
	case N_INTERP:
		return any_break(n->interp.parts);
	case N_FMT:
		return has_break(n->fmt.expr);
	case N_FINIT:
		return has_break(n->finit.value);
	case N_SLIT:
		return any_break(n->slit.inits);
	case N_ALIT:
		return any_break(n->alit.elems);
	case N_MLIT:
		return any_break(n->mlit.keys) || any_break(n->mlit.vals);
	case N_OR:
		return has_break(n->or_.expr) || has_break(n->or_.block);
	default:
		return 0; /* nested loops own their breaks; a deferred statement can't break */
	}
}

static int terminates(const struct node *n)
{
	const struct node *s;

	switch (n->kind) {
	case N_RETURN:
		return 1;
	case N_CALL:
		return is_panic(n);
	case N_BLOCK:
		if (!n->block.stmts)
			return 0;
		for (s = n->block.stmts; s->next; s = s->next) {
		}
		return terminates(s);
	case N_IF:
		return n->if_.els && terminates(n->if_.then) && terminates(n->if_.els);
	case N_FOR:
		return !n->for_.var && !n->for_.cond && !has_break(n->for_.body);
	case N_POOL:
	case N_GROUP:
		return terminates(n->pool_.body);
	case N_MATCH: /* always exhaustive */
		for (s = n->match.arms; s; s = s->next)
			if (!terminates(s->arm.body))
				return 0;
		return 1;
	default:
		return 0;
	}
}

/* ---- declarations ---- */

/* struct C.x declared again in another module: it must say the same */
static void same_cstruct(struct checker *c, struct node *s)
{
	struct node *f = s->struct_.fields;
	const struct field *g = s->ty->fields;

	for (; f && g; f = f->next, g = g->next)
		if (strcmp(f->param.name, g->name) != 0 || resolve_value_type(c, f->param.type) != g->type)
			break;
	if (f || g)
		cerr(c, s, E1335, "%s is declared differently in %s", s->ty->name, src_path(s->ty->mod));
}

static void resolve_fields(struct checker *c, struct node *s)
{
	struct node *f, *g;
	struct field **tail = &s->ty->fields;

	if (s->aux) {
		same_cstruct(c, s);
		return;
	}

	for (f = s->struct_.fields; f; f = f->next) {
		struct field *fd;

		for (g = s->struct_.fields; g != f; g = g->next)
			if (strcmp(g->param.name, f->param.name) == 0)
				cerr(c, f, E1336, "duplicate field '%s'", f->param.name);
		f->ty = resolve_value_type(c, f->param.type);
		if (s->struct_.c)
			c_int_warn(f->param.type);
		if (s->struct_.c && (f->ty == &ty_string || f->ty->kind == TY_SLICE || f->ty->kind == TY_STRUCT ||
		                     f->ty->kind == TY_MAP || f->ty->kind == TY_CHAN || f->ty->kind == TY_FN ||
		                     f->ty->kind == TY_IFACE ||
		                     f->ty == &ty_decimal || is_valopt(f->ty)))
			cerr(c, f, E1337, "a C struct field can't have the G type %s (pointers are fine)", f->ty->name);
		fd = ARENA_NEW(c->a, struct field);
		fd->name = f->param.name;
		fd->type = f->ty;
		*tail = fd;
		tail = &fd->next;
	}
}

/* Depth-first over by-value struct fields: rejects cycles and records a
 * dependencies-first order (what C needs for the definitions). */
static void order_struct(struct checker *c, struct type *t, const struct node *at)
{
	struct field *f;

	if (t->state == 2)
		return;
	if (t->state == 1)
		cerr(c, at, E1338, "struct %s contains itself by value; use a pointer (&%s)", t->name, t->name);
	t->state = 1;
	for (f = t->fields; f; f = f->next) {
		const struct type *ft = f->type;

		while (is_valopt(ft)) /* ?S holds an S by value */
			ft = ft->elem;
		if (ft->kind == TY_STRUCT || ft->kind == TY_ENUM)
			order_struct(c, (struct type *)ft, at);
	}
	t->state = 2;
	type_struct_order(t);
}

/* fn (r T) name / fn (r &T) name, T a struct of this program. Methods
 * are not in the global scope: they are found through their struct. */
static void declare_method(struct checker *c, struct node *fn)
{
	struct node *r = fn->fn.recv;
	struct type *rt = resolve_value_type(c, r->param.type), *st;
	struct field *f;
	struct sym *y;

	st = rt->kind == TY_PTR ? rt->elem : rt;
	if (st->kind != TY_STRUCT && st->kind != TY_ENUM)
		cerr(c, r, E1339, "a method receiver must be a struct or enum of this program, or a pointer to one, got %s",
		     rt->name);
	if (st->mod != c->mod)
		cerr(c, r, E1340, "methods of %s must be declared in its own module", st->name);
	for (f = st->fields; f; f = f->next)
		if (strcmp(f->name, fn->fn.name) == 0)
			cerr(c, fn, E1341, "%s has a %s '%s'; a method can't have the same name", st->name,
			     st->kind == TY_ENUM ? "variant" : "field", f->name);
	y = find_method(c, st, fn->fn.name);
	if (y)
		cerr(c, fn, E1342, "method %s.%s redeclared (previous declaration at %s)",
		     st->name, fn->fn.name, where(c, fn, y->decl));
	if (!r->param.is_mut && rt->kind == TY_PTR && !rt->ro && !mkmuted("recv"))
		rt = type_ptr_as(c->a, rt, rt->elem, 1); /* fn (r &T) reads, as fn (r const &T) */
	r->ty = rt;
	fn->ty = fn->fn.ret ? resolve_ret_type(c, fn->fn.ret) : &ty_void;
	y = ARENA_NEW(c->a, struct sym);
	y->kind = SYM_FN;
	y->name = fn->fn.name;
	y->type = fn->ty;
	y->decl = fn;
	y->next = c->methods;
	c->methods = y;
	fn->sym = y;
}

/* Types that mean the same in C as in G: numbers, bool, and pointers to
 * C types, void, numbers or such pointers (G structs, strings, slices
 * and options have no C spelling a C caller could know). */
static int c_safe(const struct type *t)
{
	if (is_ptropt(t))
		t = t->elem;
	if (t->kind == TY_PTR) {
		t = t->elem;
		return t == &ty_void || t->kind == TY_CNAME || ((t->kind == TY_PTR || is_ptropt(t)) && c_safe(t)) ||
		       t->kind == TY_INT || t->kind == TY_FLOAT || t->kind == TY_BOOL;
	}
	return t->kind == TY_INT || t->kind == TY_FLOAT || t->kind == TY_BOOL;
}

/* The parameters (nodes with ->ty set, or type nodes when types is set) and
 * result of something C calls: all c_safe. */
static void c_signature(struct checker *c, const struct node *params, const struct type *ret,
                        const struct node *at, const char *what)
{
	const struct node *p;

	for (p = params; p; p = p->next)
		if (!c_safe(p->ty))
			cerr(c, p, E1343, "%s can't take %s: use numbers, bool and pointers to C types or &void", what, p->ty->name);
	if (ret != &ty_void && !c_safe(ret))
		cerr(c, at, E1344, "%s can't return %s: use numbers, bool and pointers to C types or &void", what, ret->name);
}

/* type C.name fn(T, U) R: C's function pointer typedef name, with the
 * signature G functions passed as it must have. */
static void declare_ctype(struct checker *c, struct node *n)
{
	struct type *t, *ft;
	struct node *p;

	if (n->param.type && n->param.type->kind == N_TFN)
		n->param.type->fn.marks = 0; /* C's: unmarked (what C does through a pointer G can't see) */
	t = type_cname(c->a, n->param.name);
	ft = resolve_type(c, n->param.type);

	c_int_warn(n->param.type);
	if (ft->kind != TY_FN)
		cerr(c, n, E1345, "type C.%s needs a function type: type C.%s fn(...) R", n->param.name, n->param.name);
	if (t->cstruct)
		cerr(c, n, E1346, "C.%s is already declared as a struct", n->param.name);
	if (t->sig && t->sig != ft)
		cerr(c, n, E1347, "C.%s declared again with another signature (%s, before %s)", n->param.name, ft->name,
		     t->sig->name);
	for (p = n->param.type->fn.params; p; p = p->next)
		p->ty = resolve_type(c, p);
	c_signature(c, n->param.type->fn.params, ft->elem, n, "a C callback");
	t->sig = ft;
	n->ty = t;
}

static void declare_fn(struct checker *c, struct node *fn)
{
	struct node *p;
	struct sym *y;

	c->fn = fn; /* for the error about a literal's types */
	for (p = fn->fn.params; p; p = p->next)
		p->ty = resolve_value_type(c, p->param.type);
	if (fn->fn.recv) {
		declare_method(c, fn);
		return;
	}
	if (fn->kind == N_CFN && fn->fn.body) {
		c_signature(c, fn->fn.params, fn->ty = fn->fn.ret ? resolve_value_type(c, fn->fn.ret) : &ty_void, fn,
		            "a C function defined in G");
		if (strcmp(fn->fn.name, "main") == 0)
			cerr(c, fn, E1348, "C.main can't be defined in G; write fn main()");
	}
	if (fn->kind == N_CFN) {
		for (p = fn->fn.params; p; p = p->next)
			c_int_warn(p->param.type);
		c_int_warn(fn->fn.ret);
		fn->ty = fn->fn.ret ? resolve_value_type(c, fn->fn.ret) : &ty_void;
		for (p = fn->fn.params; p; p = p->next)
			if (p->ty == &ty_string)
				cerr(c, p, E1349, "C function %s can't take string (parameter %s); use &C.char", fn->fn.name, p->param.name);
		if (fn->ty == &ty_string)
			cerr(c, fn, E1350, "C function %s can't return string; return &C.char and use string(...)", fn->fn.name);
		for (p = fn->fn.params; p; p = p->next)
			if (p->ty->kind == TY_STRUCT || p->ty->kind == TY_SLICE || p->ty->kind == TY_MAP ||
			    p->ty->kind == TY_CHAN || p->ty->kind == TY_FN || p->ty == &ty_decimal || is_valopt(p->ty))
				cerr(c, p, E1351, "C function %s can't take %s (parameter %s): G structs, decimals, slices, maps, options and function values are not allowed (pointers are fine)", fn->fn.name, p->ty->name, p->param.name);
		if (fn->ty->kind == TY_STRUCT || fn->ty->kind == TY_SLICE || fn->ty->kind == TY_MAP ||
		    fn->ty->kind == TY_CHAN || fn->ty == &ty_decimal || is_valopt(fn->ty))
			cerr(c, fn, E1352, "C function %s can't return %s: not G structs, decimals, slices, maps, channels or options (pointers are fine)", fn->fn.name, fn->ty->name);
		if (find_in(c->cfns, fn->fn.name))
			cerr(c, fn, E1353, "C.%s declared twice", fn->fn.name);
		y = ARENA_NEW(c->a, struct sym);
		y->kind = SYM_CFN;
		y->name = fn->fn.name;
		y->type = fn->ty;
		y->decl = fn;
		if (fn->fn.waits) { /* waits: a root of may-wait */
			y->waits = 1;
			y->wait_why.at = fn;
			y->wait_why.what = "its waits declaration";
		}
		if (fn->fn.blocking) { /* blocks: the task waits while a pool thread makes the call: a wait too */
			for (p = fn->fn.params; p; p = p->next)
				if (p->ty->kind == TY_FN || (p->ty->kind == TY_CNAME && p->ty->sig))
					cerr(c, p, E1405, "blocks fn C.%s can't take a callback (parameter %s): it runs on another thread, "
					     "which must not call back into G", fn->fn.name, p->param.name);
			y->waits = 1;
			y->wait_why.at = fn;
			y->wait_why.what = "its blocks declaration";
		}
		y->next = c->cfns;
		c->cfns = y;
	} else {
		fn->ty = fn->fn.ret ? resolve_ret_type(c, fn->fn.ret) : &ty_void;
		if (fn->fn.test) { /* a test: checked like a function, but in no scope (nothing calls it) */
			y = ARENA_NEW(c->a, struct sym);
			y->kind = SYM_FN;
			y->name = fn->fn.name;
			y->type = fn->ty;
			y->decl = fn;
			y->group = c->groups;
		} else {
			y = declare(c, fn, SYM_FN, fn->fn.name, fn->ty, fn);
		}
		y->allnext = c->fns;
		c->fns = y;
		if (strcmp(fn->fn.name, "main") == 0 && c->mod == 0 &&
		    (fn->fn.params || (fn->ty != &ty_void && fn->ty != &ty_int))) {
			if (fn->fn.params)
				cerr(c, fn, E1356, "main must take no parameters and return nothing or int; this one takes %s",
				     fn->fn.params->param.name);
			cerr(c, fn, E1356, "main must take no parameters and return nothing or int; this one returns %s", fn->ty->name);
		}
	}
	fn->sym = y;
}

/* ---- generics ----
 * A generic function or struct is a template, never checked or emitted as
 * written. Its body is checked once with its type parameters as TY_PARAM
 * placeholders (what the constraint allows, nothing else); each use with
 * concrete type arguments makes an instance: a fresh copy of the
 * declaration, checked (and escape-analysed, and emitted) like hand-written
 * code, with the parameter names bound to the arguments in a scope.
 * Instances whose arguments still contain placeholders (one generic using
 * another) get signatures only. Methods of a generic struct are
 * instantiated with each struct instance. */

struct inst {
	struct type **args;
	struct type *st;  /* a struct's instance */
	struct sym *fn;   /* a function's */
	struct inst *next;
};

struct mtemp {        /* a method of a generic struct */
	struct node *decl;
	const char **names; /* the receiver's names for the struct's parameters, by position */
	struct mtemp *next;
};

struct generic {
	struct node *decl;
	const char *name;
	int mod, ntp, is_struct;
	int bad;              /* its signature failed: a use says nothing more */
	const char **names;
	int *cons;
	struct type **ph;     /* the placeholders */
	struct type **ptypes; /* fn: parameter types over the placeholders (pass 1) */
	struct mtemp *methods, **mtail;
	struct inst *insts;
	struct sym *sym;
	struct generic *next;
};

struct pending {
	struct node *decl;
	const char **names;
	struct type **args;
	int n, emit;
	struct pending *next;
};

struct sinst {
	struct type *t;
	const struct node *at;
	struct sinst *next;
};

static struct node *generic_bodies; /* the once-checked copies, for tools */

struct node *check_generic_bodies(void)
{
	return generic_bodies;
}

static int generic_arity(const struct generic *g)
{
	return g->ntp;
}

static int ph_index(const struct generic *g, const struct type *t)
{
	int i;

	for (i = 0; i < g->ntp; i++)
		if (g->ph[i] == t)
			return i;
	return -1;
}

static int satisfies(const struct type *t, int con)
{
	switch (con) {
	case CON_COMPARABLE: return type_comparable(t);
	case CON_ORDERED: return is_ordered(t);
	case CON_NUMBER: return is_num(t);
	case CON_KEY:
		return t->kind == TY_INT || t == &ty_string || t == &ty_bool || t->kind == TY_PTR ||
		       (t->kind == TY_PARAM && t->constraint == CON_KEY);
	default:
		return t != &ty_void && t != &ty_none && t != &ty_error;
	}
}

static void check_targs(struct checker *c, const struct generic *g, struct type **args, const struct node *at)
{
	int i;
	const char *why;

	for (i = 0; i < g->ntp; i++)
		if (g->ph[i]->iface) {
			if (!iface_fits(args[i], g->ph[i]->iface, &why))
				cerr(c, at, E1357, "%s's type parameter %s must fit %s, but &%s doesn't: %s", g->name, g->names[i],
				     g->ph[i]->iface->name, args[i]->name, why);
		} else if (!satisfies(args[i], g->cons[i]))
			cerr(c, at, E1358, "%s's type parameter %s must be %s, but %s isn't", g->name, g->names[i],
			     con_names[g->cons[i]], args[i]->name);
}

/* Switch to module m's top level (to instantiate a generic declared there). */
struct gctx {
	struct scope *scope;
	int mod;
};

static void gctx_enter(struct checker *c, int m, struct gctx *save)
{
	save->scope = c->scope;
	save->mod = c->mod;
	c->mods[c->mod].cfns = c->cfns;
	c->mod = m;
	c->cfns = c->mods[m].cfns;
	c->scope = &c->mods[m].scope;
}

static void gctx_leave(struct checker *c, const struct gctx *save)
{
	c->mods[c->mod].cfns = c->cfns;
	c->mod = save->mod;
	c->cfns = c->mods[save->mod].cfns;
	c->scope = save->scope;
}

/* Bind names[i] to args[i] as types, in a new scope s. */
static void bind(struct checker *c, struct scope *s, const struct node *at, const char **names,
                 struct type **args, int n)
{
	int i;

	push(c, s);
	for (i = 0; i < n; i++)
		declare(c, at, SYM_TYPE, names[i], args[i], (struct node *)at);
}

static struct type **copy_types(struct checker *c, struct type **args, int n)
{
	struct type **a = arena_alloc(c->a, (size_t)(n ? n : 1) * sizeof *a);

	memcpy(a, args, (size_t)n * sizeof *a);
	return a;
}

static int any_param(struct type **args, int n)
{
	int i;

	for (i = 0; i < n; i++)
		if (args[i]->param)
			return 1;
	return 0;
}

/* "Stack[int, string]", "m.Stack[int]" */
static const char *inst_name(struct checker *c, const struct generic *g, struct type **args)
{
	char buf[512];
	size_t k = 0;
	int i;

	k += (size_t)snprintf(buf + k, sizeof buf - k, "%s%s%s[", g->mod ? c->mods[g->mod].name : "",
	                      g->mod ? "." : "", g->name);
	for (i = 0; i < g->ntp && k < sizeof buf; i++)
		k += (size_t)snprintf(buf + k, sizeof buf - k, "%s%s", i ? ", " : "", args[i]->name);
	if (k < sizeof buf)
		snprintf(buf + k, sizeof buf - k, "]");
	return arena_strndup(c->a, buf, strlen(buf));
}

static void queue(struct checker *c, struct node *decl, const char **names, struct type **args, int n, int emit)
{
	struct pending *p = ARENA_NEW(c->a, struct pending);

	p->decl = decl;
	p->names = names;
	p->args = args;
	p->n = n;
	p->emit = emit;
	*c->pending_tail = p;
	c->pending_tail = &p->next;
}

static void declare_fn(struct checker *c, struct node *fn);

static struct type *inst_struct(struct checker *c, struct generic *g, struct type **args, const struct node *at)
{
	struct inst *in;
	struct type *st;
	struct node *clone;
	struct mtemp *m;
	struct gctx save;
	struct scope sc;
	char cname[256];
	int i, param, canonical = 1;

	for (in = g->insts; in; in = in->next) {
		for (i = 0; i < g->ntp && in->args[i] == args[i]; i++) {
		}
		if (i == g->ntp)
			return in->st;
	}
	check_targs(c, g, args, at);
	if (c->inst_depth > 64)
		cerr(c, at, E1359, "instantiating %s goes too deep (a generic using itself with ever new types?)", g->name);
	for (i = 0; i < g->ntp; i++)
		canonical &= args[i] == g->ph[i];
	param = any_param(args, g->ntp);
	st = type_struct(c->a, inst_name(c, g, args));
	snprintf(cname, sizeof cname, "gxs_g%d_%s", ++c->ninst, g->name);
	st->cname = arena_strndup(c->a, cname, strlen(cname));
	st->mod = g->mod;
	st->gen = g;
	st->targs = copy_types(c, args, g->ntp);
	st->ntargs = g->ntp;
	st->param = param;
	in = ARENA_NEW(c->a, struct inst);
	in->args = st->targs;
	in->st = st;
	in->next = g->insts;
	g->insts = in; /* before the fields: they may refer to the instance (through pointers) */
	c->inst_depth++;
	clone = ast_clone(c->a, g->decl);
	clone->struct_.tparams = NULL;
	clone->ty = st;
	gctx_enter(c, g->mod, &save);
	bind(c, &sc, g->decl, g->names, st->targs, g->ntp);
	resolve_fields(c, clone);
	pop(c);
	for (m = g->methods; m; m = m->next) {
		struct node *mc = ast_clone(c->a, m->decl);

		mc->fn.generic = 0;
		mc->fn.inst = ++c->ninst; /* an instance (tools skip them; C names come from the struct) */
		bind(c, &sc, m->decl, m->names, st->targs, g->ntp);
		declare_fn(c, mc);
		pop(c);
		if (!param || canonical)
			queue(c, mc, m->names, st->targs, g->ntp, !param);
		if (canonical) { /* the once-checked copy */
			mc->fn.inst = 0;
			mc->next = generic_bodies;
			generic_bodies = mc;
		}
	}
	gctx_leave(c, &save);
	c->inst_depth--;
	if (!param) {
		if (c->ordered) {
			order_struct(c, st, at);
		} else {
			struct sinst *u = ARENA_NEW(c->a, struct sinst);

			u->t = st;
			u->at = at;
			u->next = c->unordered;
			c->unordered = u;
		}
	}
	return st;
}

static struct sym *inst_fn(struct checker *c, struct generic *g, struct type **args, const struct node *at)
{
	struct inst *in;
	struct node *clone, *p;
	struct sym *y;
	struct gctx save;
	struct scope sc;
	int i, param;

	if (g->bad)
		unwind(c);
	for (in = g->insts; in; in = in->next) {
		for (i = 0; i < g->ntp && in->args[i] == args[i]; i++) {
		}
		if (i == g->ntp)
			return in->fn;
	}
	check_targs(c, g, args, at);
	if (c->inst_depth > 64)
		cerr(c, at, E1360, "instantiating %s goes too deep (a generic calling itself with ever new types?)", g->name);
	param = any_param(args, g->ntp);
	clone = ast_clone(c->a, g->decl);
	clone->fn.tparams = NULL;
	clone->fn.generic = 0;
	clone->fn.inst = ++c->ninst;
	args = copy_types(c, args, g->ntp);
	c->inst_depth++;
	gctx_enter(c, g->mod, &save);
	bind(c, &sc, g->decl, g->names, args, g->ntp);
	for (p = clone->fn.params; p; p = p->next)
		p->ty = resolve_value_type(c, p->param.type);
	clone->ty = clone->fn.ret ? resolve_ret_type(c, clone->fn.ret) : &ty_void;
	pop(c);
	gctx_leave(c, &save);
	c->inst_depth--;
	y = ARENA_NEW(c->a, struct sym);
	y->kind = SYM_FN;
	y->name = g->name;
	y->type = clone->ty;
	y->decl = clone;
	clone->sym = y;
	if (!param) {
		y->allnext = c->fns;
		c->fns = y;
	}
	in = ARENA_NEW(c->a, struct inst);
	in->args = args;
	in->fn = y;
	in->next = g->insts;
	g->insts = in;
	if (!param)
		queue(c, clone, g->names, args, g->ntp, 1);
	return y;
}

/* Match parameter type pt (over g's placeholders) against argument type at:
 * bind what the placeholders stand for. Mismatches are found later, when
 * the instance's parameters are checked against the arguments. */
static void unify(const struct generic *g, const struct type *pt, struct type *at, struct type **b)
{
	int i;

	if (!pt || !at || !pt->param)
		return;
	if (pt->kind == TY_PARAM) {
		if ((i = ph_index(g, pt)) >= 0 && !b[i] && at != &ty_none && at != &ty_error && at != &ty_void)
			b[i] = at;
		return;
	}
	if (pt->kind == TY_OPTION && at->kind != TY_OPTION) { /* a T passed for ?T */
		unify(g, pt->elem, at, b);
		return;
	}
	if (pt->kind != at->kind)
		return;
	switch (pt->kind) {
	case TY_PTR: case TY_SLICE: case TY_OPTION: case TY_RESULT: case TY_CHAN:
		unify(g, pt->elem, at->elem, b);
		break;
	case TY_MAP:
		unify(g, pt->key, at->key, b);
		unify(g, pt->elem, at->elem, b);
		break;
	case TY_FN:
		if (pt->nparams == at->nparams) {
			for (i = 0; i < pt->nparams; i++)
				unify(g, pt->params[i], at->params[i], b);
			unify(g, pt->elem, at->elem, b);
		}
		break;
	case TY_STRUCT:
		if (pt->gen && pt->gen == at->gen)
			for (i = 0; i < pt->ntargs; i++)
				unify(g, pt->targs[i], at->targs[i], b);
		break;
	default:
		break;
	}
}

/* Does t mention one of g's placeholders that b leaves unbound? */
static int unbound(const struct generic *g, const struct type *t, struct type **b)
{
	int i;

	if (!t || !t->param)
		return 0;
	switch (t->kind) {
	case TY_PARAM:
		return (i = ph_index(g, t)) >= 0 && !b[i];
	case TY_PTR: case TY_SLICE: case TY_OPTION: case TY_RESULT: case TY_CHAN:
		return unbound(g, t->elem, b);
	case TY_MAP:
		return unbound(g, t->key, b) || unbound(g, t->elem, b);
	case TY_FN:
		for (i = 0; i < t->nparams; i++)
			if (unbound(g, t->params[i], b))
				return 1;
		return unbound(g, t->elem, b);
	case TY_STRUCT:
		for (i = 0; i < t->ntargs; i++)
			if (unbound(g, t->targs[i], b))
				return 1;
		return 0;
	default:
		return 0;
	}
}

/* t with g's placeholders replaced by their bindings in b */
static struct type *subst(struct checker *c, const struct generic *g, struct type *t, struct type **b,
                          const struct node *at)
{
	struct type *ps[64], *args[16];
	int i;

	if (!t || !t->param)
		return t;
	switch (t->kind) {
	case TY_PARAM:
		return (i = ph_index(g, t)) >= 0 && b[i] ? b[i] : t;
	case TY_PTR: return type_ptr_as(c->a, t, subst(c, g, t->elem, b, at), t->ro);
	case TY_SLICE: return t->ro ? type_cslice(c->a, subst(c, g, t->elem, b, at)) :
	                              type_slice(c->a, subst(c, g, t->elem, b, at));
	case TY_OPTION: return type_option(c->a, subst(c, g, t->elem, b, at));
	case TY_RESULT: return type_result(c->a, subst(c, g, t->elem, b, at));
	case TY_ID: return type_id(c->a, subst(c, g, t->elem, b, at));
	case TY_MAP:
		owner_list(c, at, t->slab ? "slab" : t->cell ? "cell" : "map", subst(c, g, t->elem, b, at));
		return t->slab ? slab_type(c, subst(c, g, t->elem, b, at)) :
	                    t->cell ? cell_type(c, subst(c, g, t->elem, b, at)) :
	                              type_map(c->a, subst(c, g, t->key, b, at), subst(c, g, t->elem, b, at));
	case TY_CHAN: {
		struct type *e = subst(c, g, t->elem, b, at);

		if (!sendable(e))
			cerr(c, at, E1026, "a channel's values are copied between tasks: %s can't hold pointers, maps or channels",
			     e->name);
		type_option(c->a, e);
		return type_chan(c->a, e);
	}
	case TY_FN:
		for (i = 0; i < t->nparams && i < 64; i++)
			ps[i] = subst(c, g, t->params[i], b, at);
		return type_fn(c->a, ps, t->nparams, subst(c, g, t->elem, b, at));
	case TY_STRUCT:
		if (!t->gen)
			return t;
		for (i = 0; i < t->ntargs && i < 16; i++)
			args[i] = subst(c, g, t->targs[i], b, at);
		return inst_struct(c, t->gen, args, at);
	default:
		return t;
	}
}

static int untyped_const(struct checker *c, const struct node *a)
{
	const struct sym *y;

	if (a->kind != N_IDENT)
		return 0;
	y = lookup(c, a->ident.name);
	return y && y->kind == SYM_CONST && !y->type;
}

/* f(args) for a generic f: infer the type arguments from the arguments,
 * instantiate, check the arguments against the instance. Literals (which
 * adapt to their context) are typed after the other arguments. */
/* f[T, U]: bind the leading type parameters to the types given */
static void explicit_targs(struct checker *c, const struct node *targs, const struct generic *g, struct type **b,
                           const struct node *at)
{
	int k = 0;

	for (; targs; targs = targs->next, k++) {
		if (k >= g->ntp)
			cerr(c, at, E1361, "%s takes %d type argument%s", g->name, g->ntp, g->ntp == 1 ? "" : "s");
		b[k] = resolve_value_type(c, targs);
	}
}

/* f[T, U] as a value: the instance (every type argument given) */
static struct sym *generic_value(struct checker *c, struct node *at, struct sym *y, struct node *targs)
{
	struct generic *g = y->gen;
	struct type *b[16];
	int k;

	memset(b, 0, sizeof b);
	if (!targs)
		cerr(c, at, E1362, "generic function %s needs its type arguments to be a value: %s[...]", y->name, y->name);
	explicit_targs(c, targs, g, b, at);
	for (k = 0; k < g->ntp; k++)
		if (!b[k])
			cerr(c, at, E1363, "%s as a value needs all %d type arguments", y->name, g->ntp);
	return inst_fn(c, g, b, at);
}

static struct type *check_generic_call(struct checker *c, struct node *n, struct sym *y)
{
	struct generic *g = y->gen;
	struct type *b[16];
	struct node *a, *p;
	struct sym *f;
	int i, k, done[64];

	if (g->bad)
		unwind(c);
	memset(b, 0, sizeof b);
	explicit_targs(c, n->call.callee->kind == N_FIELD ? n->call.callee->field.targs : n->call.callee->ident.targs,
	               g, b, n);
	for (i = 0, a = n->call.args; a; a = a->next, i++) {
		if (i >= 64 || !g->decl->fn.params)
			break;
		done[i] = 0;
	}
	for (k = 0, p = g->decl->fn.params; p; p = p->next)
		k++;
	if (i != k)
		cerr(c, n, E1364, "wrong number of arguments to %s (it takes %d)", y->name, k);
	for (i = 0, a = n->call.args; a; a = a->next, i++)
		if (!is_lit(a) && a->kind != N_NONE && !untyped_const(c, a) &&
		    !(a->kind == N_ALIT && !a->alit.type && !a->alit.elems)) {
			unify(g, g->ptypes[i], (c->elem_arg = a, check_expr(c, a, NULL)), b);
			done[i] = 1;
		}
	for (i = 0, a = n->call.args; a; a = a->next, i++)
		if (!done[i]) {
			struct type *want = subst(c, g, g->ptypes[i], b, a);

			unify(g, g->ptypes[i], (c->elem_arg = a, check_expr(c, a, unbound(g, want, b) ? NULL : want)), b);
		}
	for (k = 0; k < g->ntp; k++)
		if (!b[k])
			cerr(c, n, E1365, "cannot infer %s for %s: no argument decides it", g->names[k], y->name);
	f = inst_fn(c, g, b, n);
	n->call.callee->sym = f;
	for (a = n->call.args, p = f->decl->fn.params; a && p; a = a->next, p = p->next) {
		int ro;
		struct type *pt = mkmuted("generic") ? p->ty : marks_view(c, f->decl, p, &ro);

		if (!fits(a->ty, pt))
			marks_note(c, a), cerr(c, a, E1366, "cannot use %s as %s in argument to %s", a->ty->name, pt->name, y->name);
		coerce(c, a, pt);
	}
	return f->type;
}

static struct generic *new_generic(struct checker *c, struct node *decl, const char *name, struct node *tparams,
                                   int is_struct)
{
	struct generic *g = ARENA_NEW(c->a, struct generic);
	struct node *tp, *q;
	int i = 0, k;

	g->decl = decl;
	g->name = name;
	g->mod = c->mod;
	g->is_struct = is_struct;
	for (tp = tparams; tp; tp = tp->next)
		g->ntp++;
	if (g->ntp > 16)
		cerr(c, decl, E1367, "%s has %d type parameters (at most 16)", name, g->ntp);
	g->names = arena_alloc(c->a, (size_t)g->ntp * sizeof *g->names);
	g->cons = arena_alloc(c->a, (size_t)g->ntp * sizeof *g->cons);
	g->ph = arena_alloc(c->a, (size_t)g->ntp * sizeof *g->ph);
	for (tp = tparams; tp; tp = tp->next, i++) {
		for (q = tparams; q != tp; q = q->next)
			if (strcmp(q->param.name, tp->param.name) == 0)
				cerr(c, tp, E1368, "type parameter %s given twice", tp->param.name);
		g->names[i] = tp->param.name;
		g->cons[i] = CON_NONE;
		g->ph[i] = NULL;
		if (tp->param.type) {
			for (k = 1; k <= CON_KEY && strcmp(con_names[k], tp->param.type->ident.name) != 0; k++) {
			}
			if (k > CON_KEY) { /* [W: Writer]: an interface */
				struct type *it = tp->param.type->kind == N_TNAME ? lookup_type_quiet(c, tp->param.type) : NULL;

				if (!it || it->kind != TY_IFACE)
					cerr(c, tp->param.type, E1369, "unknown constraint '%s' (comparable, ordered, number, key or an interface)",
					     tp->param.type->ident.name);
				g->ph[i] = type_param(c->a, tp->param.name, CON_NONE);
				g->ph[i]->iface = it;
				k = CON_NONE;
			}
			g->cons[i] = k;
		}
		if (!g->ph[i])
			g->ph[i] = type_param(c->a, tp->param.name, g->cons[i]);
	}
	g->mtail = &g->methods;
	g->next = c->generics;
	c->generics = g;
	return g;
}

/* Pass 0: struct Name[T] {...} */
static void declare_generic_struct(struct checker *c, struct node *n)
{
	struct generic *g = new_generic(c, n, n->struct_.name, n->struct_.tparams, 1);
	struct type *t = type_struct(c->a, n->struct_.name); /* stands in until the checked copy exists */

	t->param = 1;
	t->mod = c->mod;
	g->sym = declare(c, n, SYM_TYPE, n->struct_.name, t, n);
	g->sym->gen = g;
	n->ty = t;
}

/* Pass 0: fn (r &Name[T]) m(...) for a generic struct Name: a method template.
 * 1 if it is one (then it is recorded), 0 for an ordinary method. */
static int declare_method_template(struct checker *c, struct node *fn)
{
	const struct node *rt = fn->fn.recv->param.type, *a;
	struct sym *y;
	struct generic *g;
	struct mtemp *m;
	int i = 0;

	if (rt->kind == N_TPTR)
		rt = rt->type.elem;
	if (rt->kind != N_TNAME || rt->ident.mod)
		return 0;
	y = lookup(c, rt->ident.name);
	if (!y || !y->gen || y->kind != SYM_TYPE)
		return 0;
	g = y->gen;
	fn->fn.generic = 1;
	if (!rt->ident.targs)
		cerr(c, rt, E1370, "%s is generic: name its type parameters in the receiver, %s[...]", g->name, g->name);
	m = ARENA_NEW(c->a, struct mtemp);
	m->decl = fn;
	m->names = arena_alloc(c->a, (size_t)g->ntp * sizeof *m->names);
	for (a = rt->ident.targs; a; a = a->next, i++) {
		if (i >= g->ntp)
			break;
		if (a->kind != N_TNAME || a->ident.mod || a->ident.targs)
			cerr(c, a, E1371, "a method's receiver names its struct's type parameters: fn (s &%s[T]) ...", g->name);
		m->names[i] = a->ident.name;
	}
	if (i != g->ntp || a)
		cerr(c, rt, E1372, "%s takes %d type parameter%s", g->name, g->ntp, g->ntp == 1 ? "" : "s");
	*g->mtail = m;
	g->mtail = &m->next;
	return 1;
}

/* Pass 0: fn name[T](...) */
static void declare_generic_fn(struct checker *c, struct node *n)
{
	struct generic *g = new_generic(c, n, n->fn.name, n->fn.tparams, 0);

	n->fn.generic = 1;
	g->sym = declare(c, n, SYM_FN, n->fn.name, NULL, n);
	g->sym->gen = g;
	n->sym = g->sym;
}

/* Pass 1: a generic function's signature over its placeholders (for
 * inference), and its once-checked copy queued. */
static void generic_signature(struct checker *c, struct generic *g)
{
	struct sym *y;
	struct node *p;
	int i = 0;

	g->ptypes = arena_alloc(c->a, 64 * sizeof *g->ptypes);
	y = inst_fn(c, g, g->ph, g->decl);
	for (p = y->decl->fn.params; p && i < 64; p = p->next)
		g->ptypes[i++] = p->ty;
	g->sym->type = y->type;
	y->decl->fn.inst = 0; /* not an instance: the generic body itself, for tools */
	queue(c, y->decl, g->names, g->ph, g->ntp, 0); /* checked once, never emitted */
	y->decl->next = generic_bodies;
	generic_bodies = y->decl;
}

static struct pending *checking; /* the instance check_pending is checking */

static void check_fn(struct checker *c, struct node *fn);

static void check_pending(struct checker *c, struct node *fn)
{
	struct scope sc;

	bind(c, &sc, fn, checking->names, checking->args, checking->n);
	check_fn(c, fn);
	pop(c);
}

/* Pass 2: the instance bodies (checking them may make more instances) */
static void check_instances(struct checker *c)
{
	while (c->pending) {
		struct pending *p = c->pending;

		c->pending = p->next;
		if (!c->pending)
			c->pending_tail = &c->pending;
		enter(c, p->decl);
		checking = p;
		attempt(c, check_pending, p->decl);
		if (p->emit) {
			p->decl->next = NULL;
			*c->root_tail = p->decl;
			c->root_tail = &p->decl->next;
		}
	}
}

/* ---- constants: folded at compile time ----
 * Integers fold in i64 with explicit overflow checks; a literal beyond i64
 * is kept as written (usable, but not in arithmetic). Floats mix with
 * integers; strings join with +. Each use is replaced by a copy of the
 * folded literal, so untyped constants adapt to their context like literals. */

static void fold(struct checker *c, const struct node *e, struct cval *v);

static int64_t as_int(struct checker *c, const struct node *at, const struct cval *v)
{
	if (v->k == CK_BIG)
		cerr(c, at, E1373, "constant too large for arithmetic (beyond i64)");
	if (v->k != CK_INT)
		cerr(c, at, E1374, "integer expected in this constant expression");
	return v->i;
}

static double as_float(struct checker *c, const struct node *at, const struct cval *v)
{
	if (v->k == CK_FLOAT)
		return v->f;
	return (double)as_int(c, at, v);
}

static int as_bool(struct checker *c, const struct node *at, const struct cval *v)
{
	if (v->k != CK_BOOL)
		cerr(c, at, E1375, "bool expected in this constant expression");
	return v->b;
}

static int ck_cmp(enum tok_kind op, int c3)
{
	switch (op) {
	case T_EQ: return c3 == 0;
	case T_NE: return c3 != 0;
	case T_LT: return c3 < 0;
	case T_LE: return c3 <= 0;
	case T_GT: return c3 > 0;
	default:   return c3 >= 0;
	}
}

static int is_cmp(enum tok_kind op)
{
	return op == T_EQ || op == T_NE || op == T_LT || op == T_LE || op == T_GT || op == T_GE;
}

/* "x" + "y" -> "xy", escapes kept as written */
static const char *lit_cat(struct checker *c, const char *a, const char *b)
{
	size_t na = strlen(a), nb = strlen(b);
	char *s = arena_alloc(c->a, na + nb - 1);

	memcpy(s, a, na - 1);
	memcpy(s + na - 1, b + 1, nb - 1);
	s[na + nb - 2] = '\0';
	return s;
}

static int64_t ck_arith(struct checker *c, const struct node *at, enum tok_kind op, int64_t a, int64_t b)
{
	switch (op) {
	case T_PLUS:
		if ((b > 0 && a > INT64_MAX - b) || (b < 0 && a < INT64_MIN - b))
			break;
		return a + b;
	case T_MINUS:
		if ((b < 0 && a > INT64_MAX + b) || (b > 0 && a < INT64_MIN + b))
			break;
		return a - b;
	case T_STAR:
		if (a == 0 || b == 0)
			return 0;
		if (a == -1)
			return b == INT64_MIN ? (cerr(c, at, E1376, "constant overflow in *"), 0) : -b;
		if (b == -1)
			return a == INT64_MIN ? (cerr(c, at, E1376, "constant overflow in *"), 0) : -a;
		if (a > 0 ? (b > 0 ? a > INT64_MAX / b : b < INT64_MIN / a)
		          : (b > 0 ? a < INT64_MIN / b : a < INT64_MAX / b))
			break;
		return a * b;
	case T_SLASH:
	case T_PERCENT:
		if (b == 0)
			cerr(c, at, E1377, "constant division by zero");
		if (a == INT64_MIN && b == -1)
			break;
		return op == T_SLASH ? a / b : a % b;
	case T_SHL:
		if (b < 0 || b > 63)
			cerr(c, at, E1378, "constant shift count %lld out of range", (long long)b);
		if (a < 0 || (b > 0 && a > (INT64_MAX >> b)))
			break;
		return a << b;
	case T_SHR:
		if (b < 0 || b > 63)
			cerr(c, at, E1378, "constant shift count %lld out of range", (long long)b);
		return a >= 0 ? a >> b : -((-(a + 1)) >> b) - 1;
	case T_AMP:
		return (int64_t)((uint64_t)a & (uint64_t)b);
	case T_PIPE:
		return (int64_t)((uint64_t)a | (uint64_t)b);
	case T_CARET:
		return (int64_t)((uint64_t)a ^ (uint64_t)b);
	default:
		cerr(c, at, E1379, "operator %s is not allowed in a constant expression", tok_text(op));
	}
	cerr(c, at, E1380, "constant overflow in %s", tok_text(op));
	return 0; /* not reached */
}

static void fold_binary(struct checker *c, const struct node *e, const struct cval *l,
                        const struct cval *r, struct cval *v)
{
	enum tok_kind op = e->bin.op;

	if (op == T_ANDAND || op == T_OROR) {
		int a = as_bool(c, e, l), b = as_bool(c, e, r);

		v->k = CK_BOOL;
		v->b = op == T_ANDAND ? a && b : a || b;
		return;
	}
	if (l->k == CK_STR || r->k == CK_STR) {
		if (op != T_PLUS || l->k != CK_STR || r->k != CK_STR)
			cerr(c, e, E1381, "only + joins constant strings");
		v->k = CK_STR;
		v->s = lit_cat(c, l->s, r->s);
		return;
	}
	if (l->k == CK_BOOL || r->k == CK_BOOL) {
		if ((op != T_EQ && op != T_NE) || l->k != r->k)
			cerr(c, e, E1382, "operator %s does not apply to bools", tok_text(op));
		v->k = CK_BOOL;
		v->b = (l->b == r->b) == (op == T_EQ);
		return;
	}
	if (l->k == CK_FLOAT || r->k == CK_FLOAT) {
		double a = as_float(c, e, l), b = as_float(c, e, r);

		if (is_cmp(op)) {
			v->k = CK_BOOL;
			v->b = ck_cmp(op, (a > b) - (a < b));
			return;
		}
		if (op == T_PLUS)
			v->f = a + b;
		else if (op == T_MINUS)
			v->f = a - b;
		else if (op == T_STAR)
			v->f = a * b;
		else if (op == T_SLASH && b != 0)
			v->f = a / b;
		else if (op == T_SLASH)
			cerr(c, e, E1377, "constant division by zero");
		else
			cerr(c, e, E1383, "operator %s does not apply to floats", tok_text(op));
		if (!(v->f - v->f == 0))
			cerr(c, e, E1384, "constant float overflow");
		v->k = CK_FLOAT;
		return;
	}
	{
		int64_t a = as_int(c, e, l), b = as_int(c, e, r);

		if (is_cmp(op)) {
			v->k = CK_BOOL;
			v->b = ck_cmp(op, (a > b) - (a < b));
			return;
		}
		v->k = CK_INT;
		v->i = ck_arith(c, e, op, a, b);
	}
}

static void fold(struct checker *c, const struct node *e, struct cval *v)
{
	struct cval l, r;
	struct sym *y;
	uint64_t u;

	memset(v, 0, sizeof *v);
	switch (e->kind) {
	case N_INT:
		if (!int_lit_value(e->raw.text, &u))
			cerr(c, e, E1045, "integer literal %s is too large", e->raw.text);
		if (u > (uint64_t)INT64_MAX) {
			v->k = CK_BIG;
			v->s = e->raw.text;
		} else {
			v->k = CK_INT;
			v->i = (int64_t)u;
		}
		return;
	case N_CHAR:
		v->k = CK_INT;
		v->i = (int64_t)char_lit_value(e->raw.text);
		return;
	case N_FLOAT:
		v->k = CK_FLOAT;
		v->f = strtod(e->raw.text, NULL);
		return;
	case N_STR:
		v->k = CK_STR;
		v->s = e->raw.text;
		return;
	case N_BOOL:
		v->k = CK_BOOL;
		v->b = e->bool_.value;
		return;
	case N_IDENT:
		y = lookup(c, e->ident.name);
		if (!y || y->kind != SYM_CONST)
			cerr(c, e, E1385, "%s is not a constant", e->ident.name);
		check_poison(c, y);
		fold(c, y->cval, v);
		return;
	case N_UNARY:
		fold(c, e->unary.operand, &l);
		if (e->unary.op == T_MINUS) {
			if (l.k == CK_FLOAT) {
				v->k = CK_FLOAT;
				v->f = -l.f;
				return;
			}
			if (l.k == CK_BIG && int_lit_value(l.s, &u) && u == (uint64_t)INT64_MAX + 1) {
				v->k = CK_INT;
				v->i = INT64_MIN;
				return;
			}
			if (as_int(c, e, &l) == INT64_MIN)
				cerr(c, e, E1386, "constant overflow in -");
			v->k = CK_INT;
			v->i = -l.i;
			return;
		}
		if (e->unary.op == T_TILDE) {
			v->k = CK_INT;
			v->i = (int64_t)~(uint64_t)as_int(c, e, &l);
			return;
		}
		if (e->unary.op == T_NOT) {
			v->k = CK_BOOL;
			v->b = !as_bool(c, e, &l);
			return;
		}
		break;
	case N_BINARY:
		fold(c, e->bin.lhs, &l);
		fold(c, e->bin.rhs, &r);
		fold_binary(c, e, &l, &r, v);
		return;
	default:
		break;
	}
	cerr(c, e, E1387, "not a constant expression");
}

static struct node *lit_digits(struct checker *c, const struct node *at, uint64_t u)
{
	char buf[24];
	int k = snprintf(buf, sizeof buf, "%llu", (unsigned long long)u);
	struct node *n = node_new(c->a, N_INT, at->line, at->col);

	n->raw.text = arena_strndup(c->a, buf, (size_t)k);
	return n;
}

/* The folded value as a literal node (negative integers as -N). */
static struct node *cval_node(struct checker *c, const struct node *at, const struct cval *v)
{
	struct node *n;
	char buf[40];
	int k = 0;

	switch (v->k) {
	case CK_INT:
		if (v->i >= 0)
			return lit_digits(c, at, (uint64_t)v->i);
		n = node_new(c->a, N_UNARY, at->line, at->col);
		n->unary.op = T_MINUS;
		n->unary.operand = lit_digits(c, at, (uint64_t)(-(v->i + 1)) + 1);
		return n;
	case CK_BIG:
		n = node_new(c->a, N_INT, at->line, at->col);
		n->raw.text = v->s;
		return n;
	case CK_FLOAT:
		for (k = 15; k <= 17; k++) {
			snprintf(buf, sizeof buf, "%.*g", k, v->f);
			if (strtod(buf, NULL) == v->f)
				break;
		}
		n = node_new(c->a, N_FLOAT, at->line, at->col);
		n->raw.text = arena_strndup(c->a, buf, strlen(buf));
		return n;
	case CK_BOOL:
		n = node_new(c->a, N_BOOL, at->line, at->col);
		n->bool_.value = v->b;
		return n;
	default:
		n = node_new(c->a, N_STR, at->line, at->col);
		n->raw.text = v->s;
		return n;
	}
}

/* for mut x in xs: a fresh, unchecked copy of xs's path (names, fields,
 * derefs: what check_for allows) for a use of x, at line, col */
static struct node *path_copy(struct checker *c, const struct node *t, int line, int col)
{
	struct node *n = ARENA_NEW(c->a, struct node);

	memset(n, 0, sizeof *n);
	n->kind = t->kind;
	n->line = line;
	n->col = col;
	if (t->kind == N_IDENT) {
		n->ident.name = t->ident.name;
		n->ident.mod = t->ident.mod;
	} else if (t->kind == N_FIELD) {
		n->field.base = path_copy(c, t->field.base, line, col);
		n->field.name = t->field.name;
		n->field.nline = line;
		n->field.ncol = col;
	} else {
		n->unary.op = t->unary.op;
		n->unary.operand = path_copy(c, t->unary.operand, line, col);
	}
	return n;
}

static struct node *copy_lit(struct checker *c, const struct node *t)
{
	struct node *n = ARENA_NEW(c->a, struct node);

	*n = *t;
	n->next = NULL;
	if (t->kind == N_UNARY)
		n->unary.operand = copy_lit(c, t->unary.operand);
	return n;
}

/* const K = [...] (or const K []T = [...]): a table, not a folded value */
static int is_table(const struct node *n)
{
	return n->cst.value->kind == N_ALIT || (n->cst.type && n->cst.type->kind == N_TSLICE);
}

/* an element of a table (or the value of a struct field in one): a literal
 * (named constants are replaced by theirs), a numeric conversion of a
 * literal, a nested table, an enum variant without fields, or a struct
 * literal of such values */
static void table_elems(struct checker *c, const struct node *lit);
static void table_value(struct checker *c, const struct node *v)
{
	const struct node *f;

	if (v->kind == N_ALIT) {
		table_elems(c, v);
		return;
	}
	if (v->kind == N_SLIT) {
		if (v->slit.variant)
			cerr(c, v, E1388, "a constant table can't hold an enum variant with fields yet (E.V{...}): only E.V, "
			     "a variant without them");
		for (f = v->slit.inits; f; f = f->next)
			table_value(c, f->finit.value);
		return;
	}
	if (v->kind == N_FIELD && v->field.base->sym && v->field.base->sym->kind == SYM_TYPE && v->ty &&
	    v->ty->kind == TY_ENUM)
		return; /* Enum.Variant */
	if (is_lit(v) || v->kind == N_STR || v->kind == N_BOOL)
		return;
	if (v->kind == N_CALL && v->call.callee->sym && v->call.callee->sym->kind == SYM_TYPE && is_num(v->ty) &&
	    v->call.args && is_lit(v->call.args))
		return;
	cerr(c, v, E1389, "a constant table holds constants: literals, named constants, T(literal), E.V, S{...} and "
	     "[...] of them");
}

static void table_elems(struct checker *c, const struct node *lit)
{
	const struct node *x;

	for (x = lit->alit.elems; x; x = x->next)
		table_value(c, x);
}

/* Pass 1b: a table's type, once every constant is declared */
static void check_table(struct checker *c, struct node *n)
{
	struct type *want = NULL, *t;

	if (n->cst.type) {
		t = resolve_value_type(c, n->cst.type);
		if (t->kind != TY_SLICE)
			cerr(c, n->cst.type, E1390, "a constant table is a slice: const %s []T = [...]", n->cst.name);
		want = type_slice(c->a, t->elem);
	}
	if (n->cst.value->kind != N_ALIT)
		cerr(c, n->cst.value, E1391, "a constant table is a slice literal: const %s = [...]", n->cst.name);
	t = check_expr(c, n->cst.value, want);
	if (t->elem == &ty_decimal)
		cerr(c, n->cst.value, E1392, "a constant table can't hold decimals yet");
	table_elems(c, n->cst.value);
	ro_elem_ok(c, n, t->elem);
	n->ty = n->sym->type = type_cslice(c->a, t->elem);
}

static void declare_const(struct checker *c, struct node *n)
{
	struct cval v;
	struct node *lit;
	struct type *t = NULL;

	if (is_table(n)) { /* typed in pass 1b, when the constants it may name are known */
		n->sym = declare(c, n, SYM_TABLE, n->cst.name, NULL, n);
		return;
	}

	fold(c, n->cst.value, &v);
	lit = cval_node(c, n->cst.value, &v);
	if (n->cst.type) {
		struct type *got;

		t = resolve_value_type(c, n->cst.type);
		if (t == &ty_decimal) { /* exact: the literal as written, not its binary float */
			const struct node *x = n->cst.value;

			if (x->kind == N_UNARY && x->unary.op == T_MINUS)
				x = x->unary.operand;
			if (x->kind != N_INT && x->kind != N_FLOAT)
				cerr(c, n->cst.value, E1393, "a decimal constant is a literal (arithmetic on constants is done in "
				     "binary floating point)");
			lit = copy_lit(c, n->cst.value);
		}
		if (!is_num(t) && t != &ty_bool && t != &ty_string)
			cerr(c, n->cst.type, E1394, "a constant must be a number, bool or string");
		got = check_expr(c, copy_lit(c, lit), t);
		if (got != t)
			cerr(c, n->cst.value, E1395, "cannot use %s as %s in a constant", got->name, t->name);
	}
	n->sym = declare(c, n, SYM_CONST, n->cst.name, t, n);
	n->sym->cval = lit;
}

static void declare_cconst(struct checker *c, struct node *n)
{
	struct sym *y;

	c_int_warn(n->param.type);
	n->ty = resolve_value_type(c, n->param.type);
	if (n->ty->kind == TY_STRUCT || n->ty->kind == TY_SLICE || n->ty->kind == TY_MAP ||
	    n->ty->kind == TY_CHAN || n->ty == &ty_decimal || n->ty == &ty_string || is_valopt(n->ty))
		cerr(c, n, E1396, "a C constant must have a scalar or pointer type");
	if (find_in(c->cfns, n->param.name))
		cerr(c, n, E1353, "C.%s declared twice", n->param.name);
	y = ARENA_NEW(c->a, struct sym);
	y->kind = SYM_CCONST;
	y->name = n->param.name;
	y->type = n->ty;
	y->decl = n;
	y->next = c->cfns;
	c->cfns = y;
	n->sym = y;
}

/* the fn type that may do what a and b each
 * may (the same parameters and result), or NULL */
static struct type *fn_join(struct checker *c, const struct type *a, const struct type *b)
{
	struct type *j;

	if (a->kind != TY_FN || b->kind != TY_FN || !a->marked || !b->marked || a->mbase != b->mbase)
		return NULL;
	j = fn_marked(c, a->mbase->params, a->mbase->nparams, a->mbase->elem, a->pmut | b->pmut,
	              a->pinto | b->pinto, a->pkeep | b->pkeep, a->wctx > b->wctx ? a->wctx : b->wctx);
	return a->nowait && b->nowait ? type_fn_nowait(c->a, j) : j; /* may wait if either may */
}

/* the function being checked: a mut local of fn type takes the join of
 * the values given to it anywhere in the function (a loop may call it
 * before the assignment): what an assignment found, by the local's let */
static struct join { const char *name; int line, col; struct type *t; } joins[64];
static int njoins;

static struct type *join_of(const struct node *let)
{
	int i;

	for (i = 0; i < njoins; i++)
		if (joins[i].line == let->line && joins[i].col == let->col && !strcmp(joins[i].name, let->let.name))
			return joins[i].t;
	return NULL;
}

static void join_add(const struct node *let, struct type *t)
{
	int i;

	for (i = 0; i < njoins; i++)
		if (joins[i].line == let->line && joins[i].col == let->col && !strcmp(joins[i].name, let->let.name)) {
			joins[i].t = t;
			return;
		}
	if (njoins < 64) {
		joins[njoins].name = let->let.name;
		joins[njoins].line = let->line;
		joins[njoins].col = let->col;
		joins[njoins++].t = t;
	}
}

static void check_fn1(struct checker *c, struct node *fn);

/* Under the marks a function whose fn-typed local was given more marks
 * than its first value is checked again from a copy of its body taken
 * before, the local declared with the join; meanwhile what the first check
 * says waits (diag_buf), and is said only if it stands */
static void check_fn(struct checker *c, struct node *fn)
{
	struct join saved_joins[64];
	struct node *pristine = NULL;
	int round, nl0 = nlets, nerr0 = c->nerr, own = 0, nj0 = njoins, ns0 = nseen_err;

	memcpy(saved_joins, joins, sizeof joins); /* (an instance checked inside another function's check) */
	njoins = 0;
	if (fn->fn.marks && fn->fn.body && !mkmuted("fnjoin") && !diag_buf) {
		pristine = ast_clone(c->a, fn->fn.body);
		diag_buf = tmpfile();
		own = diag_buf != NULL;
	}
	for (round = 0;; round++) {
		c->join_retry = 0;
		if (attempt(c, check_fn1, fn)) {
			if (own)
				diag_flush();
			memcpy(joins, saved_joins, sizeof joins);
			njoins = nj0;
			unwind(c); /* (as an error out of check_fn1 always did) */
		}
		if (!c->join_retry || !pristine || round == 4)
			break;
		fn->fn.body = ast_clone(c->a, pristine); /* again, with the joins */
		nlets = nl0;
		c->nerr = nerr0;
		nnotes = 0;
		while (nseen_err > ns0) /* the buffered errors are dropped: they will be said again */
			free(seen_err[--nseen_err]);
		if (own) {
			fclose(diag_buf);
			diag_buf = tmpfile();
		}
	}
	if (own)
		diag_flush();
	memcpy(joins, saved_joins, sizeof joins);
	njoins = nj0;
}

/* a parameter (or receiver) of a copied type: scratch, and mut on it is an error that says what to write */
static void value_param(struct checker *c, const struct node *fn, struct node *p)
{
	if (!fn->fn.marks || !p->ty || fn->fn.inst || fn->fn.generic || p->ty->param || !is_value_type(p->ty) ||
	    p->ty->kind == TY_PTR)
		return;
	if (p->param.is_mut)
		cerr(c, p, E1397, "mut on '%s' (%s): it is copied into %s, so what it writes is its own and no caller sees "
		     "it; drop mut (a parameter of this type may always be changed), or take a pointer (mut %s &%s) "
		     "to change the caller's (gx fix drops it)", p->param.name, p->ty->name, fn->fn.name, p->param.name, p->ty->name);
	p->param.scratch = 1;
}

static void check_fn1(struct checker *c, struct node *fn)
{
	struct scope s;
	struct node *p;
	int may_fall_off;

	push(c, &s);
	if (fn->fn.recv) {
		int ro;
		struct type *t = marks_view(c, fn, fn->fn.recv, &ro);

		value_param(c, fn, fn->fn.recv);
		fn->fn.recv->sym = declare(c, fn->fn.recv, SYM_VAR, fn->fn.recv->param.name, t, fn->fn.recv);
		fn->fn.recv->sym->is_mut = fn->fn.recv->param.is_mut || fn->fn.recv->param.scratch;
		fn->fn.recv->sym->ro = ro;
	}
	for (p = fn->fn.params; p; p = p->next) {
		int ro;
		struct type *t = marks_view(c, fn, p, &ro);

		value_param(c, fn, p);
		p->sym = declare(c, p, SYM_VAR, p->param.name, t, p);
		p->sym->is_mut = p->param.is_mut || p->param.scratch;
		p->sym->ro = ro;
	}
	c->ret = fn->ty;
	c->fn = fn;
	c->loops = 0;
	c->groups = 0;
	check_block(c, fn->fn.body);
	if (fn->fn.marks && !fn->fn.inst && !fn->fn.generic) { /* TESTING 9: a mut nothing uses */
		struct node **lets;
		const struct node **fns;
		int k, nl = check_lets(&lets, &fns);

		for (k = nl - 1; k >= 0 && fns[k] == fn; k--) { /* this function's locals (stage C) */
			const struct sym *y = lets[k]->sym;

			if (lets[k]->let.is_mut && y && !y->mut_used && !y->modified && !y->reassigned &&
			    strncmp(y->name, "gxm__", 5) != 0 && /* (a temporary of the compiler's: not the user's mut) */
			    !mkmuted("lwarn")) /* (written through, a second name's mut says so: kept) */
				cwarn_unneeded(lets[k], W1003, "mut isn't needed on '%s': nothing here changes it, writes through it, or hands "
				      "it on where it could be written%s", y->name,
				      lets[k]->let.value->copy ? " (if the copy out of the owner is what mut is for, write "
				      ".clone() on the read and drop mut)" : "");
		}
	}
	/* (a parameter's mut nothing uses: warned of after the escape walk, esc_into, when it is known whether
	 * the function is used as a value, which makes its marks part of a type) */
	/* void functions and ! functions (success) may fall off their end */
	may_fall_off = fn->ty == &ty_void || (fn->ty->kind == TY_RESULT && fn->ty->elem == &ty_void);
	if (!may_fall_off && !terminates(fn->fn.body)) {
		const struct type *rt = fn->fn.recv ? fn->fn.recv->ty : NULL;

		if (rt)
			cerr(c, fn, E1398, "method %s.%s must end in a return statement",
			     (rt->kind == TY_PTR ? rt->elem : rt)->name, fn->fn.name);
		cerr(c, fn, E1399, "function %s must end in a return statement", fn->fn.name);
	}
	pop(c);
}

/* enum E { V { fields } W }: E is a tagged union; each variant with fields
 * gets a payload struct "E.V" (C name gxs_<len>E_V, unique). */
/* A struct or enum type of the current module: named mod.Name (C: gxs_<index>_Name)
 * outside the main module, so modules may reuse names. */
static struct type *module_type(struct checker *c, const char *name)
{
	struct type *t = type_struct(c->a, name);
	size_t nm, nn = strlen(name);
	char *s;

	t->mod = c->mod;
	if (c->mod == 0)
		return t;
	nm = strlen(c->mods[c->mod].name);
	s = arena_alloc(c->a, nm + nn + 2);
	snprintf(s, nm + nn + 2, "%s.%s", c->mods[c->mod].name, name);
	t->name = s;
	s = arena_alloc(c->a, nn + 32);
	snprintf(s, nn + 32, "gxs_%d_%s", c->mod, name);
	t->cname = s;
	return t;
}

static void declare_enum(struct checker *c, struct node *n)
{
	struct type *t = module_type(c, n->enum_.name);
	struct field **tail = &t->fields;
	struct node *v, *w;

	t->kind = TY_ENUM;
	n->ty = t;
	n->sym = declare(c, n, SYM_TYPE, n->enum_.name, t, n);
	for (v = n->enum_.variants; v; v = v->next) {
		struct field *f = ARENA_NEW(c->a, struct field);

		for (w = n->enum_.variants; w != v; w = w->next)
			if (strcmp(w->struct_.name, v->struct_.name) == 0)
				cerr(c, v, E1400, "duplicate variant '%s'", v->struct_.name);
		f->name = v->struct_.name;
		f->type = &ty_void;
		if (v->struct_.fields) {
			const char *en = t->cname + 4; /* after "gxs_": unique per module */
			size_t ne = strlen(t->name), nc = strlen(en), nv = strlen(v->struct_.name);
			char *name = arena_alloc(c->a, ne + nv + 2), *cn = arena_alloc(c->a, nc + nv + 32);

			snprintf(name, ne + nv + 2, "%s.%s", t->name, v->struct_.name);
			v->ty = f->type = type_struct(c->a, name);
			snprintf(cn, nc + nv + 32, "gxs_%lu%s_%s", (unsigned long)nc, en, v->struct_.name);
			v->ty->cname = cn;
			v->ty->mod = c->mod;
		}
		*tail = f;
		tail = &f->next;
	}
}

/* struct C.x { ... } is C's `struct x`; type C.x struct { ... } a typedef
 * name. Either way C.x gets the declared fields (read-only, the claim). */
static void declare_cstruct(struct checker *c, struct node *n)
{
	struct type *t = type_cname(c->a, n->struct_.name);
	size_t k = strlen(n->struct_.name);
	char *tag;

	if (t->cstruct && t->mod == c->mod)
		cerr(c, n, E1401, "%s declared twice", t->name);
	if (t->cstruct) { /* in another module too: compared once the fields are resolved */
		n->aux = 1;
		n->ty = t;
		return;
	}
	t->cstruct = 1;
	t->mod = c->mod;
	if (n->struct_.c == 1) {
		tag = arena_alloc(c->a, k + 8);
		memcpy(tag, "struct ", 7);
		memcpy(tag + 7, n->struct_.name, k + 1);
		t->cname = tag;
	}
	n->ty = t;
}

static void esc_report_fn(struct checker *c, struct node *n)
{
	int nerr0 = c->nerr;

	cerr_go_fn();
	esc_fn(c->esc, n);
	if (c->nerr != nerr0) /* its escape errors are out (cerr_go): nothing more about this function */
		unwind(c);
	esc_noalloc(c->esc, n);
	esc_into(c->esc, n);
}

static void setting_elsewhere(struct checker *c, struct node *n)
{
	cerr(c, n, E1402, "#%s belongs in the main file: it describes the program, not a module%s", n->raw.name,
	     strcmp(n->raw.name, "stdout") == 0 ? " (a module that needs its output now calls flush())" : "");
}

static void setting_twice(struct checker *c, struct node *n)
{
	cerr(c, n, E1403, "#%s given twice", n->raw.name);
}

static void signature_item(struct checker *c, struct node *n)
{
	generic_signature(c, n->sym->gen);
}

static void declare_item(struct checker *c, struct node *n)
{
	if (n->kind == N_FN && n->fn.generic)
		return; /* a template: see generics */
	if (n->kind == N_CONST)
		declare_const(c, n);
	else if (n->kind == N_CCONST)
		declare_cconst(c, n);
	else if (n->kind == N_FN || n->kind == N_CFN)
		declare_fn(c, n);
	else if (n->kind == N_CTYPE)
		declare_ctype(c, n);
}

/* Functions with bodies: G functions and C functions defined in G. */
static int has_body(const struct node *n)
{
	return (n->kind == N_FN && !n->fn.generic) || (n->kind == N_CFN && n->fn.body);
}

/* Pass 2b: a literal of constants bound to an immutable local that is only
 * read (indexed, .len, cloned, looped over, interpolated, passed for a
 * const []T parameter) can't be written, grown or kept by anyone: it is
 * emitted as static data (alit.rodata) instead of an array made on every
 * evaluation. Sound by counting: a local qualifies only when every use the
 * walk sees is read-only and they are all its uses (sym->reads), so a use
 * the walk misses (a C block, a node it doesn't know) keeps the literal as
 * it was. */
struct rod {
	const struct sym *y;     /* counting this local's uses: all, and read-only ones */
	int all, uses;
	struct node **cand;      /* collecting candidates (LETs) */
	int ncand, cap;
	struct arena *a;
};

static int rod_elems(const struct node *lit)
{
	const struct node *x;

	if (!lit->alit.elems || !lit->ty || lit->ty->kind != TY_SLICE || lit->ty->elem == &ty_decimal)
		return 0;
	for (x = lit->alit.elems; x; x = x->next) {
		if (is_lit(x) || x->kind == N_STR || x->kind == N_BOOL)
			continue;
		if (x->kind == N_CALL && x->call.callee->sym && x->call.callee->sym->kind == SYM_TYPE && is_num(x->ty) &&
		    x->call.args && !x->call.args->next && is_lit(x->call.args))
			continue;
		return 0;
	}
	return 1;
}

/* whether argument x of call is for a const []T parameter */
static int rod_ro_param(const struct node *call, const struct node *x)
{
	const struct node *callee = call->call.callee, *a, *p;
	const struct type *t = NULL;
	int i;

	for (a = call->call.args, i = 0; a && a != x; a = a->next, i++)
		;
	if (!a)
		return 0; /* the callee itself */
	if (callee->sym && callee->sym->kind == SYM_FN && callee->sym->decl) {
		for (p = callee->sym->decl->fn.params; p && i > 0; p = p->next, i--)
			;
		t = p ? p->ty : NULL;
	} else if ((!callee->sym || callee->sym->kind == SYM_VAR) && callee->ty && callee->ty->kind == TY_FN &&
	           i < callee->ty->nparams) {
		t = callee->ty->params[i]; /* through a function value: its type says const */
	}
	return t && t->kind == TY_SLICE && t->ro;
}

static int rod_read_only(const struct node *x, const struct node *p)
{
	switch (p->kind) {
	case N_INDEX: /* xs[i]: the binding is immutable, so no xs[i] = v and no &xs[i] */
		return p->index.base == x;
	case N_FIELD:
		return p->field.base == x && (strcmp(p->field.name, "len") == 0 || strcmp(p->field.name, "clone") == 0);
	case N_FOR:
		return p->for_.coll == x;
	case N_FMT:
	case N_INTERP:
		return 1;
	case N_CALL:
		return rod_ro_param(p, x);
	default:
		return 0;
	}
}

static void rod_walk(void *ctx, const struct node *n, const struct node *parent)
{
	struct rod *r = ctx;

	if (r->y) {
		if (n->kind == N_IDENT && n->sym == r->y) {
			r->all++;
			if (parent && rod_read_only(n, parent))
				r->uses++;
			return;
		}
	} else if (n->kind == N_LET && n->sym && n->sym->kind == SYM_VAR && !n->sym->is_mut && !n->sym->addr_taken &&
	           !n->sym->amp_taken && !n->sym->reassigned && n->sym->reads > 0 && n->let.value &&
	           n->let.value->kind == N_ALIT && !n->let.value->alit.list && rod_elems(n->let.value)) {
		if (r->ncand == r->cap) {
			struct node **c = arena_alloc(r->a, sizeof *c * (size_t)(r->cap = r->cap ? 2 * r->cap : 8));

			if (r->ncand)
				memcpy(c, r->cand, sizeof *c * (size_t)r->ncand);
			r->cand = c;
		}
		r->cand[r->ncand++] = (struct node *)n;
	}
	ast_each(n, rod_walk, r);
}

static void mark_rodata(struct arena *a, struct node *fn)
{
	struct rod r = { NULL, 0, 0, NULL, 0, 0, a };
	int i;

	rod_walk(&r, fn->fn.body, fn);
	for (i = 0; i < r.ncand; i++) {
		r.y = r.cand[i]->sym;
		r.all = r.uses = 0;
		rod_walk(&r, fn->fn.body, fn);
		if (r.uses == r.all && r.all == r.y->reads)
			r.cand[i]->let.value->alit.rodata = 1;
	}
}

static void add_global(struct checker *c, enum sym_kind k, const char *name, struct type *t)
{
	struct sym *y = ARENA_NEW(c->a, struct sym);

	y->kind = k;
	y->name = name;
	y->type = t;
	y->next = c->scope->syms;
	c->scope->syms = y;
}

void check_file(struct arena *a, const char *path, struct node *root)
{
	static struct checker c; /* static: the_checker points at it (one check per process) */
	struct scope globals;
	struct node *n, *v;
	size_t i;
	int k;

	c.a = a;
	c.path = path;
	c.scope = NULL;
	c.mod = 0;
	c.cfns = NULL;
	c.methods = NULL;
	c.failed_meths = NULL;
	c.binding = 0;
	c.fn = NULL;
	c.fns = NULL;
	c.recover = NULL;
	c.nerr = 0;
	while (nseen_err > 0)
		free(seen_err[--nseen_err]);
	c.ret = &ty_void;
	c.loops = 0;
	c.allow_wrapped = 0;
	c.in_defer = 0;
	c.loop_base = 0;
	c.pool_depth = 0;
	push(&c, &globals);
	for (i = 0; i < n_builtins; i++) {
		add_global(&c, SYM_TYPE, builtins[i].name, builtins[i].type);
		if (builtins[i].type->kind == TY_INT) { /* u8%(x): what the lexer makes of it */
			size_t len = strlen(builtins[i].name);
			char *w = arena_alloc(a, len + 2);

			memcpy(w, builtins[i].name, len);
			memcpy(w + len, "%", 2);
			add_global(&c, SYM_TYPE, w, builtins[i].type);
		}
	}
	add_global(&c, SYM_BUILTIN, "print", &ty_void);
	add_global(&c, SYM_BUILTIN, "println", &ty_void);
	add_global(&c, SYM_BUILTIN, "panic", &ty_void);
	add_global(&c, SYM_BUILTIN, "assert", &ty_void);
	add_global(&c, SYM_BUILTIN, "assert_eq", &ty_void);
	add_global(&c, SYM_BUILTIN, "error", &ty_error);
	add_global(&c, SYM_TYPE, "ErrorKind", type_error_kind(a));
	add_global(&c, SYM_TYPE, "Error", type_error_value(a));
	add_global(&c, SYM_BUILTIN, "eprintln", &ty_void);
	add_global(&c, SYM_BUILTIN, "eprint", &ty_void);
	add_global(&c, SYM_BUILTIN, "exit", &ty_void);
	add_global(&c, SYM_BUILTIN, "lift", &ty_void);
	add_global(&c, SYM_BUILTIN, "slab", &ty_void);
	add_global(&c, SYM_BUILTIN, "bind", &ty_void);
	add_global(&c, SYM_BUILTIN, "cview", &ty_string);
	add_global(&c, SYM_BUILTIN, "flush", &ty_void);
	add_global(&c, SYM_BUILTIN, "yield", &ty_void);
	add_global(&c, SYM_BUILTIN, "sleep", &ty_void);
	add_global(&c, SYM_BUILTIN, "wait_read", &ty_void);
	add_global(&c, SYM_BUILTIN, "wait_write", &ty_void);
	add_global(&c, SYM_BUILTIN, "wait_read_for", &ty_void);
	add_global(&c, SYM_BUILTIN, "wait_write_for", &ty_void);
	add_global(&c, SYM_BUILTIN, "parallel", &ty_void);
	add_global(&c, SYM_BUILTIN, "cell", &ty_void);
	/* The built-in library returns these; intern them so their typedefs always exist. */
	type_slice(a, &ty_string);
	type_result(a, &ty_string);
	type_result(a, &ty_i64);
	type_result(a, &ty_f64);
	type_slice(a, &ty_u8);
	type_option(a, &ty_int);
	type_option(a, &ty_string);
	/* Modules: one per source file, each scope under the builtins; then the
	 * names imports bind. */
	c.mods = arena_alloc(a, (size_t)src_count() * sizeof *c.mods);
	for (k = 0; k < src_count(); k++) {
		const char *b = strrchr(src_path(k), '/'), *e;

		b = b ? b + 1 : src_path(k);
		e = strrchr(b, '.');
		c.mods[k].name = arena_strndup(a, b, e ? (size_t)(e - b) : strlen(b));
		c.mods[k].scope.syms = NULL;
		c.mods[k].scope.parent = &globals;
		c.mods[k].cfns = NULL;
	}
	for (n = root->root.items; n; n = n->next)
		if (n->kind == N_IMPORT) {
			struct sym *y;

			enter(&c, n);
			y = lookup(&c, n->raw.name);
			if (y && y->kind == SYM_MODULE)
				cerr(&c, n, E1404, "a module named '%s' is already imported (at %s); name this one: import other \"%s\"",
				     n->raw.name, where(&c, n, y->decl), n->raw.text);
			declare(&c, n, SYM_MODULE, n->raw.name, NULL, n)->mod = n->aux;
		}
	c.generics = NULL;
	c.pending = NULL;
	c.pending_tail = &c.pending;
	c.unordered = NULL;
	c.ordered = 0;
	c.inst_depth = 0;
	c.ninst = 0;
	for (c.root_tail = &root->root.items; *c.root_tail; c.root_tail = &(*c.root_tail)->next) {
	}
	{ /* #stdout, #taskstack, #maphash: the program's, so the main file's, each once */
		const struct node *m;

		for (n = root->root.items; n; n = n->next) {
			if (n->kind != N_SETTING)
				continue;
			enter(&c, n);
			for (m = root->root.items; m != n; m = m->next)
				if (m->kind == N_SETTING && !(m->line >> LINE_SHIFT) && strcmp(m->raw.name, n->raw.name) == 0)
					break;
			if (n->line >> LINE_SHIFT)
				attempt(&c, setting_elsewhere, n);
			else if (m != n)
				attempt(&c, setting_twice, n);
		}
	}
	/* Pass 0: interface names, struct names (C structs too), generic
	 * templates, then the fields and interfaces' methods, then a dependency
	 * order. */
	the_checker = &c;
	decl_arena = c.a;
	for (n = root->root.items; n; n = n->next)
		if (n->kind == N_IFACE && (enter(&c, n), 1))
			attempt(&c, declare_iface, n);
	for (n = root->root.items; n; n = n->next)
		if (enter(&c, n), n->kind == N_ENUM)
			declare_enum(&c, n);
		else if (n->kind == N_STRUCT && n->struct_.c)
			declare_cstruct(&c, n);
		else if (n->kind == N_STRUCT && n->struct_.tparams)
			declare_generic_struct(&c, n);
		else if (n->kind == N_STRUCT) {
			n->ty = module_type(&c, n->struct_.name);
			n->sym = declare(&c, n, SYM_TYPE, n->struct_.name, n->ty, n);
		} else if (n->kind == N_FN && n->fn.tparams && !n->fn.recv) {
			declare_generic_fn(&c, n);
		}
	for (n = root->root.items; n; n = n->next)
		if (n->kind == N_FN && n->fn.recv && (enter(&c, n), 1))
			declare_method_template(&c, n);
	for (n = root->root.items; n; n = n->next)
		if (enter(&c, n), n->kind == N_STRUCT && !n->struct_.tparams)
			resolve_fields(&c, n);
		else if (n->kind == N_ENUM)
			for (v = n->enum_.variants; v; v = v->next)
				if (v->struct_.fields)
					resolve_fields(&c, v);
	for (n = root->root.items; n; n = n->next)
		if (n->kind == N_IFACE && n->ty && (enter(&c, n), 1))
			attempt(&c, resolve_iface, n);
	for (n = root->root.items; n; n = n->next)
		if ((n->kind == N_STRUCT && !n->struct_.c && !n->struct_.tparams) || n->kind == N_ENUM)
			order_struct(&c, n->ty, n);
	{
		struct sinst *u;
		struct generic *g;

		for (u = c.unordered; u; u = u->next) /* instances the fields above made */
			order_struct(&c, u->t, u->at);
		c.ordered = 1;
		for (g = c.generics; g; g = g->next) /* each generic struct's once-checked copy */
			if (g->is_struct && (enter(&c, g->decl), 1))
				g->sym->type = g->decl->ty = inst_struct(&c, g, g->ph, g->decl);
	}
	/* Pass 1: all signatures, so call order in the source doesn't matter. */
	for (n = root->root.items; n; n = n->next) {
		enter(&c, n);
		if (!attempt(&c, declare_item, n))
			continue;
		n->sym = NULL; /* its body is not checked */
		if (n->kind == N_CONST)
			poison(&c, n->cst.name, SYM_CONST);
		else if (n->kind == N_FN && !n->fn.recv)
			poison(&c, n->fn.name, SYM_FN);
		else if (n->kind == N_FN) {
			struct fmeth *m = ARENA_NEW(c.a, struct fmeth);

			m->fn = n;
			m->next = c.failed_meths;
			c.failed_meths = m;
		}
	}
	{
		struct generic *g;

		for (g = c.generics; g; g = g->next)
			if (!g->is_struct && (enter(&c, g->decl), 1) && attempt(&c, signature_item, g->decl))
				g->bad = 1;
	}
	/* Pass 1b: constant tables, which may name any constant */
	for (n = root->root.items; n; n = n->next)
		if (n->kind == N_CONST && n->sym && n->sym->kind == SYM_TABLE && (enter(&c, n), 1))
			attempt(&c, check_table, n);
	/* Pass 2: bodies, then those of instances (which may make more). */
	for (n = root->root.items; n; n = n->next)
		if (has_body(n) && n->sym && (enter(&c, n), 1))
			attempt(&c, check_fn, n);
	check_instances(&c);
	check_nerr = c.nerr;
	if (c.nerr)
		held_flush(0);
	if (c.nerr && check_lenient) {
		pop(&c);
		return;
	}
	if (c.nerr)
		exit(1);
	for (n = root->root.items; n; n = n->next)
		if (has_body(n) && n->kind == N_FN)
			mark_rodata(c.a, n);
	/* Pass 3: pools. Summaries to a fixpoint, then the checks. */
	{
		struct esc esc = {0};

		all_fns = c.fns;
		all_methods = c.methods;
		esc.c = &c;
		esc.a = c.a;
		esc.report = 0;
		esc.nloops = 0;
		esc.kept = esc.scratch = esc.or_call = NULL;
		esc.failing = esc.dying = 0;
		do {
			esc.changed = 0;
			for (n = root->root.items; n; n = n->next)
				if (has_body(n))
					esc_fn(&esc, n);
		} while (esc.changed);
		esc.report = 1; /* (a function's escape errors: cerr_go, one a line) */
		c.esc = &esc;
		for (n = root->root.items; n; n = n->next)
			if (has_body(n) && (enter(&c, n), 1))
				attempt(&c, esc_report_fn, n);
		/* Pass 4: views of lists are borrows (after the summaries) */
		{
			int more;

			do {
				more = 0;
				for (n = root->root.items; n; n = n->next)
					if (has_body(n) && (enter(&c, n), 1))
						more |= borrow_sum(&c, n);
			} while (more);
		}
		for (n = root->root.items; n; n = n->next)
			if (has_body(n) && (enter(&c, n), 1))
				attempt(&c, borrow_fn, n);
		check_nerr = c.nerr;
		if (c.nerr && !check_lenient)
			exit(1);
	}
	held_flush(!c.nerr);
	if (uses_decimal) /* the runtime's parse_decimal returns one */
		type_result(a, &ty_decimal);
	pop(&c);
}
