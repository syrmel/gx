#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "check.h"
#include "emit.h"
#include "tidy.h"
#include "types.h"
#include "util.h"

/* Mangling uses disjoint prefixes, so nothing can collide:
 *   G functions  gx_NAME      locals/params  v_NAME
 *   other modules     gx_<module index>_NAME, structs gxs_<index>_NAME
 *   methods           gxm_<length of S>S_NAME (S: the type's C name after gxs_)
 *   enum tags         gxk_<length of E>E_VARIANT (E as for methods)
 *   temporaries       gxt_...      runtime        gxr_...
 *   function literals gxl_<module index>_<line>_<column>
 *   thunks            gxf_<C name of the function>: a function as a value
 *                     (a function value is { code, ctx }; code takes ctx first);
 *                     gxfb_<C name>: bound, its first parameter from ctx;
 *                     gxfv_<C name>: boxes a first parameter that isn't a pointer
 *   C functions       NAME as declared                              */

struct emitter {
	FILE *o;
	const char *path;
	struct arena *a;
	int depth; /* indentation */
	int tmp;   /* counter for gxt_ temporaries */
	int nrodata; /* static literals emitted (gxl_N_d) */
	struct type *ret; /* return type of the function being emitted */
	struct dframe *frames; /* defer scopes, innermost first */
	int fa;                /* the function saved its entry arena in gxt_fa (it has a pool) */
	int sw;                /* C switches (enum matches) open inside the innermost loop */
	int brk;               /* the innermost loop's label gxt_brkN, for break inside a switch */
	int brk_used;          /* a goto to it was written */
	int ctx;               /* the precedence the next expression's context needs (enum prec) */
	struct pdecl *pdecls;  /* gxc -P: the function's locals and the arena each was declared in */
	const char *sel;       /* the innermost select's arms (gxt_N), while its bodies are emitted */
};

/* gxc -P: a local or parameter, and the C expression of the arena current
 * where it was declared (what it may hold must live at least as long) */
struct pdecl {
	const struct sym *sym;
	const char *arena;
	struct pdecl *next;
};

/* C precedence, loosest first. An expression is written bare where its
 * context accepts its precedence and parenthesized where not; a context
 * says what it accepts by setting e->ctx (emit_in), and emit_expr resets it
 * to P_POSTFIX, the safe default, for everything nested. */
enum prec { P_FULL, P_ASSIGN, P_COND, P_LOR, P_LAND, P_BOR, P_BXOR, P_BAND, P_EQ, P_REL, P_SHIFT,
	P_ADD, P_MUL, P_UNARY, P_POSTFIX };

static void emit_expr(struct emitter *e, const struct node *n);
static void emit_ix(struct emitter *e, struct node *n);
static void emit_in(struct emitter *e, const struct node *n, int ctx);
static int bound_by_ptr(const struct node *fn);
static void emit_arg(struct emitter *e, const struct node *n);
static void emit_test_main(struct emitter *e, struct node *root);
static void emit_addr(struct emitter *e, const struct node *x);
static void emit_operand(struct emitter *e, const struct node *x, const struct type *t, int ctx);
static void emit_stmt(struct emitter *e, struct node *n);
static const char *slice_sfx(const struct type *t);
static const char *sort_sfx(struct emitter *e, const struct type *t);
static const char *map_sfx(const struct type *t);
static void emit_enum_def(struct emitter *e, const struct type *t);
static void emit_def(struct emitter *e, struct type *t);
static void emit_fn_types(struct emitter *e);
static void emit_iface_types(struct emitter *e);
static void emit_iface_helpers(struct emitter *e);
static void emit_iface_tables(struct emitter *e);
static const char *iface_table(struct emitter *e, const struct type *t, const struct type *it);
static const char *iface_table_(struct emitter *e, const struct type *t, const struct type *it, int byval);
static void emit_fn_helpers(struct emitter *e);
static void emit_sort(struct emitter *e, const struct type *t);
static void emit_mlit(struct emitter *e, const struct node *n);
static void emit_spawn(struct emitter *e, struct node *n);
static void emit_parallels(struct emitter *e);
static void emit_map_assign(struct emitter *e, struct node *lhs, enum tok_kind op, struct node *rhs, int line);
static void push_frame(struct emitter *e, int loop);
static struct dnode *raw_defer(struct emitter *e, const struct node *at, const char *text);
static void pop_frame(struct emitter *e);
static void run_defers(struct emitter *e, int to_loop);
static int is_region(const struct type *t);
static const char *copy_sfx(struct emitter *e, const struct type *t);
static int crosses_pool(const struct emitter *e);
static const char *copy_err_out(struct emitter *e, const char *err, int line);
static const char *cat2(struct emitter *e, const char *a, const char *b);
static int has_ref(const struct type *t);
static int has_ref_(const struct type *t, int refs);
static const char *prov_stmt_(struct emitter *e, const struct type *t, int refs, const char *dst, const char *v,
                              const char *line);
static const char *prov_stmt(struct emitter *e, const struct type *t, const char *dst, const char *v,
                             const char *line);
static const char *decl_arena(struct emitter *e);
static void prov_declare(struct emitter *e, const struct sym *sym, const char *arena);
static void prov_local(struct emitter *e, const struct sym *sym, const char *v, const char *arena, int line);
static const char *prov_fallback(const struct emitter *e, const struct node *x);
static void prov_store(struct emitter *e, const struct node *target, const struct type *t, const char *fb, int line);
static void emit_provs(struct emitter *e, int pass);
static int is_ptropt(const struct type *t)
{
	return t->kind == TY_OPTION && t->elem->kind == TY_PTR;
}

/* An option that is its value, with a sentinel for none: ?&T (NULL) and
 * ?id[T] (0: no generation is 0), not a { ok, val } struct. */
static const char *push_arena(struct emitter *e, int aux);
static int is_bareopt(const struct type *t)
{
	return t->kind == TY_OPTION && (t->elem->kind == TY_PTR || t->elem->kind == TY_ID);
}

/* none of a bare option */
static const char *bare_none(const struct type *t)
{
	return t->elem->kind == TY_ID ? "0" : "NULL";
}

/* recv.m(...), not module.f(...) */
static int is_method(const struct node *callee)
{
	return callee->kind == N_FIELD && callee->sym && callee->sym->kind == SYM_FN && callee->sym->decl->fn.recv;
}

/* ---- low-level output ---- */

/* C string literal; octal escapes are always 3 digits, so no greedy-escape traps. */
static void put_cbytes(FILE *o, const unsigned char *s, size_t n)
{
	size_t i;

	fputc('"', o);
	for (i = 0; i < n; i++) {
		unsigned c = s[i];

		switch (c) {
		case '\n': fputs("\\n", o); break;
		case '\t': fputs("\\t", o); break;
		case '\r': fputs("\\r", o); break;
		case '\\': fputs("\\\\", o); break;
		case '"':  fputs("\\\"", o); break;
		case '?':  fputs("\\?", o); break; /* -std=c11 enables trigraphs */
		default:
			if (c >= 0x20 && c < 0x7f)
				fputc((int)c, o);
			else
				fprintf(o, "\\%03o", c);
		}
	}
	fputc('"', o);
}

static void line_dir(struct emitter *e, int line)
{
	const char *f = src_name(line);

	fprintf(e->o, "#line %d ", src_line(line));
	put_cbytes(e->o, (const unsigned char *)f, strlen(f));
	fputc('\n', e->o);
}

static const char *strfmt(struct emitter *e, const char *fmt, ...);

/* A source location as a runtime argument (for panics): the line in the main
 * file, GXR_AT(file, line) in another. */
static const char *at(struct emitter *e, int line)
{
	if (line >> LINE_SHIFT)
		return strfmt(e, "GXR_AT(%d, %d)", line >> LINE_SHIFT, line & LINE_MASK);
	return strfmt(e, "%d", line);
}

static void indent(struct emitter *e)
{
	int i;

	for (i = 0; i < e->depth; i++)
		fputc('\t', e->o);
}

static void emit_type(struct emitter *e, const struct type *t)
{
	if (is_bareopt(t))
		t = t->elem; /* ?&T is a plain, nullable pointer; ?id[T] a handle, 0 for none */
	if (t->kind == TY_PTR) {
		emit_type(e, t->elem);
		fputc('*', e->o);
		return;
	}
	fputs(t->cname, e->o);
}

/* printf into the emitter's arena */
static const char *strfmt(struct emitter *e, const char *fmt, ...)
{
	va_list ap;
	char *buf;
	int k;

	va_start(ap, fmt);
	k = vsnprintf(NULL, 0, fmt, ap);
	va_end(ap);
	buf = arena_alloc(e->a, (size_t)k + 1);
	va_start(ap, fmt);
	vsnprintf(buf, (size_t)k + 1, fmt, ap);
	va_end(ap);
	return buf;
}

/* gxk_<len><Enum>_<Variant>: the tag constant of a variant (named like
 * methods, by the C name after "gxs_", unique across modules) */
static const char *tag_of(struct emitter *e, const struct type *t, const char *variant)
{
	return strfmt(e, "gxk_%lu%s_%s", (unsigned long)strlen(t->cname + 4), t->cname + 4, variant);
}

/* the tag constant of variant i */
static const char *tag_at(struct emitter *e, const struct type *t, int i)
{
	const struct field *f = t->fields;

	while (i-- > 0)
		f = f->next;
	return tag_of(e, t, f->name);
}

/* " (void)v_NAME;" for a variable nothing reads, which C would warn about */
static void mark_unread(struct emitter *e, const struct sym *y, const char *name)
{
	if (!y || y->reads <= 0)
		fprintf(e->o, " (void)v_%s;", name);
}

/* Does C already do T's arithmetic with wrapping (an unsigned type no narrower than int)? */
static int wraps(const struct type *t)
{
	return !t->is_signed && t->bits >= 32;
}

/* +% -% *% as + - *, for the code they share */
static enum tok_kind unwrap_op(enum tok_kind op)
{
	return op == T_ADDW ? T_PLUS : op == T_SUBW ? T_MINUS : op == T_MULW ? T_STAR : op;
}

/* Can every value of from be a to (an integer conversion that never panics)? */
static int int_fits(const struct type *from, const struct type *to)
{
	if (to->is_signed)
		return from->is_signed ? from->bits <= to->bits : from->bits < to->bits;
	return !from->is_signed && from->bits <= to->bits;
}

/* T(x), an integer to an integer type that may not hold it: checked at run
 * time (a literal was checked by gxc; u8%(x) truncates) */
static int checked_conv(const struct node *n)
{
	const struct node *x = n->call.args, *f = n->call.callee;

	if (!n->ty || n->ty->kind != TY_INT || !x || !x->ty || x->ty->kind != TY_INT || int_fits(x->ty, n->ty))
		return 0;
	if (f->kind == N_IDENT && strchr(f->ident.name, '%'))
		return 0;
	return !(x->kind == N_INT || x->kind == N_CHAR ||
	         (x->kind == N_UNARY && x->unary.op == T_MINUS && x->unary.operand->kind == N_INT));
}

/* Unsigned type wide enough to do T's arithmetic without promotion to signed int. */
static const char *wide(const struct type *t)
{
	return t->bits <= 32 ? "uint32_t" : "uint64_t";
}

static const char *sfx(const struct type *t)
{
	return t == &ty_int ? "i64" : t->name;
}

/* ---- runtime ---- */

static const struct {
	const struct type *t;
	const char *min;     /* NULL for unsigned */
	const char *lo, *hi; /* exclusive bounds for float -> int */
} ints[] = {
	{ &ty_i8,    "INT8_MIN",  "-129.0", "128.0" },
	{ &ty_i16,   "INT16_MIN", "-32769.0", "32768.0" },
	{ &ty_i32,   "INT32_MIN", "-2147483649.0", "2147483648.0" },
	{ &ty_i64,   "INT64_MIN", "-9223372036854777856.0", "9223372036854775808.0" },
	{ &ty_u8,    NULL, "-1.0", "256.0" },
	{ &ty_u16,   NULL, "-1.0", "65536.0" },
	{ &ty_u32,   NULL, "-1.0", "4294967296.0" },
	{ &ty_u64,   NULL, "-1.0", "18446744073709551616.0" },
	{ &ty_usize, NULL, "-1.0", "((double)SIZE_MAX + 1.0)" },
};

static const char std_includes[] =
	"#include <errno.h>\n"
	"#include <float.h>\n"
	"#include <stdbool.h>\n"
	"#include <stddef.h>\n"
	"#include <stdint.h>\n"
	"#include <stdio.h>\n"
	"#include <stdlib.h>\n"
	"#include <string.h>\n";

static const char runtime_head[] =
	"\n/* ---- G runtime ---- */\n"
	"_Static_assert(sizeof(int) == 4, \"G assumes a 32-bit int\");\n"
	"_Static_assert((-1 >> 1) == -1, \"G assumes arithmetic right shift\");\n"
	"_Static_assert(sizeof(size_t) == 8, \"G assumes a 64-bit size_t (a map index word holds a 24-bit hash tag)\");\n"
	"#ifndef GXR_THREADS\n#define GXR_THREADS 0\n#endif\n"
	"#if GXR_THREADS /* per thread: the arenas, the task scheduler */\n#define GXR_TLS _Thread_local\n#else\n#define GXR_TLS\n#endif\n"
	"#ifndef GXR_POSIX\n#define GXR_POSIX 0\n#endif\n";

static const char runtime_panic[] =
	"/* The first panic (or stack overflow) reports and ends the program. A panic\n"
	" * in another thread meanwhile waits for it to; one in the same thread (a\n"
	" * panic while panicking) ends the program at once. */\n"
	"static GXR_TLS char gxr_panic_me; /* its address: this thread */\n"
	"static void *volatile gxr_panicker;\n"
	"static void gxr_panic_claim(void)\n"
	"{\n"
	"#if (defined(__GNUC__) || defined(__clang__)) && !defined(__TINYC__)\n"
	"\tvoid *none = NULL;\n"
	"\tif (__atomic_compare_exchange_n(&gxr_panicker, &none, (void *)&gxr_panic_me, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST))\n"
	"\t\treturn;\n"
	"#else /* no threads (tcc has none) */\n"
	"\tif (!gxr_panicker) {\n"
	"\t\tgxr_panicker = &gxr_panic_me;\n"
	"\t\treturn;\n"
	"\t}\n"
	"#endif\n"
	"\tif (gxr_panicker == (void *)&gxr_panic_me)\n"
	"\t\t_Exit(2);\n"
	"\tfor (;;) {\n"
	"#if GXR_POSIX\n"
	"\t\tpause();\n"
	"#endif\n"
	"\t}\n"
	"}\n"
	"/* a panic in a task also says where the task was spawned; the task runtime\n"
	" * (when the program has one) sets the hook: the running task's spawn line, 0 for a main */\n"
	"static GXR_TLS int (*gxr_task_line)(void);\n"
	"static void gxr_panic_where(void)\n"
	"{\n"
	"\tint l = gxr_task_line ? gxr_task_line() : 0;\n"
	"\tif (l)\n"
	"\t\tfprintf(stderr, \"\\tin the task spawned at %s:%d\\n\", gxr_files[(unsigned)l >> GXR_LINE_SHIFT],\n"
	"\t\t        l & ((1 << GXR_LINE_SHIFT) - 1));\n"
	"}\n"
	"#if (defined(__GNUC__) || defined(__clang__)) && !defined(__TINYC__)\n"
	"#define GXR_NOINLINE __attribute__((noinline)) /* helpers that aren't hot (making a list) */\n"
	"#else\n"
	"#define GXR_NOINLINE\n"
	"#endif\n"
	"/* cold and out of line: every check's failing branch is one call, so the\n"
	" * checks leave the functions holding them small enough to inline */\n"
	"#if (defined(__GNUC__) || defined(__clang__)) && !defined(__TINYC__)\n"
	"__attribute__((noinline, cold))\n"
	"#endif\n"
	"static _Noreturn void gxr_panic(int line, const char *msg)\n"
	"{\n"
	"\tgxr_panic_claim();\n"
	"\tfprintf(stderr, \"%s:%d: panic: %s\\n\", gxr_files[(unsigned)line >> GXR_LINE_SHIFT],\n"
	"\t        line & ((1 << GXR_LINE_SHIFT) - 1), msg);\n"
	"\tgxr_panic_where();\n"
	"\tif (getenv(\"GX_ABORT\"))\n"
	"\t\tabort();\n"
	"\texit(2);\n"
	"}\n"
	"/* a position or a range out of bounds, with the numbers: \"index 7 out of range\n"
	" * (len 3)\". A position that is negative as an int64 prints as one (an index\n"
	" * converted to size_t is a huge number). tidy drops them when unused, so the\n"
	" * attribute is a macro on the definition's own line */\n"
	"#if (defined(__GNUC__) || defined(__clang__)) && !defined(__TINYC__)\n"
	"#define GXR_COLD __attribute__((noinline, cold))\n"
	"#else\n"
	"#define GXR_COLD\n"
	"#endif\n"
	"static GXR_COLD _Noreturn void gxr_panic_idx(int line, const char *what, size_t i, size_t len)\n"
	"{\n"
	"\tchar msg[96];\n"
	"\tsnprintf(msg, sizeof msg, \"%s %lld out of range (len %zu)\", what, (long long)(int64_t)i, len);\n"
	"\tgxr_panic(line, msg);\n"
	"}\n"
	"static GXR_COLD _Noreturn void gxr_panic_sub(int line, const char *what, size_t lo, size_t hi, size_t len)\n"
	"{\n"
	"\tchar msg[128];\n"
	"\tsnprintf(msg, sizeof msg, \"%s [%lld:%lld] out of range (len %zu)\", what, (long long)(int64_t)lo,\n"
	"\t         (long long)(int64_t)hi, len);\n"
	"\tgxr_panic(line, msg);\n"
	"}\n";

/* Stack overflow (POSIX only; not under AddressSanitizer or ThreadSanitizer,
 * which handle faults themselves): every thread runs signal handlers on a
 * stack of its own, so a fault in a guard region can still say what
 * happened, as a panic with no line (status 2). Any other fault keeps its
 * default action. Emitted after the tasks' runtime (it reads the running
 * task's stack). */
static const char runtime_fault[] =
	"#if defined(__has_feature)\n"
	"#if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer)\n"
	"#define GXR_SANITIZED 1\n"
	"#endif\n"
	"#endif\n"
	"#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)\n"
	"#define GXR_SANITIZED 1\n"
	"#endif\n"
	"#if GXR_POSIX && !defined(GXR_SANITIZED)\n"
	"#define GXR_FAULT 1\n"
	"#ifndef GXR_STACK_SIZE\n"
	"#define GXR_STACK_SIZE ((size_t)256 * 1024) /* a task's; #taskstack sets it */\n"
	"#endif\n"
	"/* a parallel worker's: glibc's default (musl's is 128 KB), or #taskstack if larger */\n"
	"#define GXR_THREAD_STACK (GXR_STACK_SIZE > ((size_t)8 << 20) ? GXR_STACK_SIZE : ((size_t)8 << 20))\n"
	"static GXR_TLS char *gxr_stack_lo; /* this thread's stack, main's or a worker's: about its low end */\n"
	"static GXR_TLS const char *gxr_stack_who;\n"
	"static GXR_TLS void *gxr_altstack;\n"
	"static int gxr_fault_abort; /* GX_ABORT: the default action, for a core dump */\n"
	"static void gxr_on_fault(int sig, siginfo_t *si, void *uc)\n"
	"{\n"
	"\tchar *a = si->si_addr;\n"
	"\tconst char *who = NULL;\n"
	"\t(void)uc;\n"
	"#if GXR_TASKS\n"
	"\tif (gxr_self_ && gxr_self_ != &gxr_main_task && a >= gxr_self_->stack && a < gxr_self_->stack + GXR_GUARD)\n"
	"\t\twho = \"a task\";\n"
	"#endif\n"
	"\t/* below the thread's stack, or just inside it (what lies above main's frame) */\n"
	"\tif (!who && gxr_stack_lo && a >= gxr_stack_lo - ((size_t)1 << 20) && a < gxr_stack_lo + ((size_t)256 << 10))\n"
	"\t\twho = gxr_stack_who;\n"
	"\tif (who && !gxr_fault_abort) {\n"
	"\t\tconst char *parts[4];\n"
	"\t\tint i;\n"
	"\t\tparts[0] = gxr_files[0];\n"
	"\t\tparts[1] = \": panic: stack overflow in \";\n"
	"\t\tparts[2] = who;\n"
	"\t\tparts[3] = \" (recursion too deep?)\\n\";\n"
	"\t\tgxr_panic_claim();\n"
	"\t\tfor (i = 0; i < 4; i++)\n"
	"\t\t\tif (write(2, parts[i], strlen(parts[i])) < 0)\n"
	"\t\t\t\tbreak;\n"
	"\t\t_exit(2); /* not exit(): this is a signal handler, and what stdout holds is lost */\n"
	"\t}\n"
	"\tsignal(sig, SIG_DFL); /* returning faults again, with the default action */\n"
	"}\n"
	"/* this thread's handler stack, and where its own stack ends: top is a local\n"
	" * of its first function, size the stack's (0: unknown, no message) */\n"
	"static void gxr_fault_thread(void *top, size_t size, const char *who)\n"
	"{\n"
	"\tstack_t ss;\n"
	"\tif (!(gxr_altstack = malloc((size_t)64 << 10)))\n"
	"\t\treturn;\n"
	"\tss.ss_sp = gxr_altstack;\n"
	"\tss.ss_size = (size_t)64 << 10;\n"
	"\tss.ss_flags = 0;\n"
	"\tif (sigaltstack(&ss, NULL) != 0) {\n"
	"\t\tfree(gxr_altstack);\n"
	"\t\tgxr_altstack = NULL;\n"
	"\t\treturn;\n"
	"\t}\n"
	"\tgxr_stack_lo = size && size < (uintptr_t)top ? (char *)top - size : NULL;\n"
	"\tgxr_stack_who = who;\n"
	"}\n"
	"static void gxr_fault_end(void)\n"
	"{\n"
	"\tstack_t ss;\n"
	"\tif (!gxr_altstack)\n"
	"\t\treturn;\n"
	"\tmemset(&ss, 0, sizeof ss);\n"
	"\tss.ss_flags = SS_DISABLE;\n"
	"\tif (sigaltstack(&ss, NULL) == 0)\n"
	"\t\tfree(gxr_altstack);\n"
	"\tgxr_altstack = NULL;\n"
	"}\n"
	"static void gxr_fault_main(void *top)\n"
	"{\n"
	"\tstruct sigaction sa;\n"
	"\tstruct rlimit rl;\n"
	"\tsize_t size = 0;\n"
	"\tif (getrlimit(RLIMIT_STACK, &rl) == 0 && rl.rlim_cur != RLIM_INFINITY)\n"
	"\t\tsize = (size_t)rl.rlim_cur;\n"
	"\tgxr_fault_abort = getenv(\"GX_ABORT\") != NULL;\n"
	"\tgxr_fault_thread(top, size, \"main\");\n"
	"\tmemset(&sa, 0, sizeof sa);\n"
	"\tsa.sa_sigaction = gxr_on_fault;\n"
	"\tsa.sa_flags = SA_SIGINFO | SA_ONSTACK;\n"
	"\tsigemptyset(&sa.sa_mask);\n"
	"\tsigaction(SIGSEGV, &sa, NULL);\n"
	"\tsigaction(SIGBUS, &sa, NULL);\n"
	"}\n"
	"#else\n"
	"#define GXR_FAULT 0\n"
	"#ifndef GXR_STACK_SIZE\n"
	"#define GXR_STACK_SIZE ((size_t)256 * 1024)\n"
	"#endif\n"
	"#define GXR_THREAD_STACK (GXR_STACK_SIZE > ((size_t)8 << 20) ? GXR_STACK_SIZE : ((size_t)8 << 20))\n"
	"#endif\n";

/* Global arena: never freed while running; main frees it on normal exit.
 * Every string's bytes live in NUL-terminated storage (literal, arena, C),
 * so s.ptr[s.len] is always readable; cstr() relies on that. */
static const char runtime_str[] =
	"typedef struct { const char *ptr; size_t len; } gxr_str;\n"
	"union gxr_max { long long ll; long double ld; double d; void *p; void (*fp)(void); };\n"
	"struct gxr_align { char c; union gxr_max u; };\n"
	"#define GXR_ALIGN offsetof(struct gxr_align, u)\n"
	"struct gxr_chunk { struct gxr_chunk *next; size_t cap; union gxr_max data[]; };\n"
	"/* under AddressSanitizer, arena memory not handed out is poisoned, and each\n"
	" * allocation is followed by GXR_REDZONE poisoned bytes: a C overrun of one\n"
	" * object into the next (both bumped out of one chunk, where ASan's own\n"
	" * redzones around malloc blocks can't see) is caught. Normal builds: 0. */\n"
	"#if defined(__SANITIZE_ADDRESS__)\n"
	"#define GXR_ASAN 1\n"
	"#elif defined(__has_feature)\n"
	"#if __has_feature(address_sanitizer)\n"
	"#define GXR_ASAN 1\n"
	"#endif\n"
	"#endif\n"
	"#if GXR_ASAN\n"
	"void __asan_poison_memory_region(void const volatile *addr, size_t size);\n"
	"void __asan_unpoison_memory_region(void const volatile *addr, size_t size);\n"
	"#define GXR_REDZONE ((size_t)16)\n"
	"#define GXR_POISON(p, n) __asan_poison_memory_region((p), (n))\n"
	"#define GXR_UNPOISON(p, n) __asan_unpoison_memory_region((p), (n))\n"
	"#else\n"
	"#define GXR_REDZONE ((size_t)0)\n"
	"#define GXR_POISON(p, n) ((void)(p), (void)(n))\n"
	"#define GXR_UNPOISON(p, n) ((void)(p), (void)(n))\n"
	"#endif\n"
	"struct gxr_cleanup { void (*fn)(void *); void *p; struct gxr_cleanup *next; };\n"
	"/* exact: every allocation its own chunk of exactly its size (map entries) */\n"
	"struct gxr_arena { struct gxr_chunk *chunks; char *next; size_t left; struct gxr_arena *up;\n"
	"\tstruct gxr_cleanup *cleanups; int exact; int pool; };\n"
	"static GXR_TLS struct gxr_arena gxr_global;\n"
	"static GXR_TLS struct gxr_arena *gxr_cur_;\n"
	"/* the current arena; a thread's starts as its global one */\n"
	"static inline struct gxr_arena **gxr_curp(void)\n{\n\tif (!gxr_cur_)\n\t\tgxr_cur_ = &gxr_global;\n\treturn &gxr_cur_;\n}\n"
	"#define gxr_cur (*gxr_curp())\n"
	"/* the first failed write to stdout: its errno, for the exit message (gxr_werrno)\n"
	" * and the first since flush() last said (gxr_wpend) */\n"
	"static int gxr_werrno, gxr_wpend;\n"
	"static void gxr_wfail(void)\n{\n"
	"\tint e = errno ? errno : EIO;\n"
	"#if (defined(__GNUC__) || defined(__clang__)) && !defined(__TINYC__)\n"
	"\tint z = 0;\n"
	"\t__atomic_compare_exchange_n(&gxr_werrno, &z, e, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED);\n"
	"\tz = 0;\n"
	"\t__atomic_compare_exchange_n(&gxr_wpend, &z, e, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED);\n"
	"#else /* no threads (tcc has none) */\n"
	"\tif (!gxr_werrno)\n\t\tgxr_werrno = e;\n"
	"\tif (!gxr_wpend)\n\t\tgxr_wpend = e;\n"
	"#endif\n}\n";
/* Chunks pools gave back, kept for the next pool of this thread: a pool per
 * loop iteration would otherwise malloc and free a chunk each time, which
 * for 4 KB chunks is glibc's slow path (the order book's input: 0.6 s ->
 * 0.25 s). Only the two base sizes; at most 4 + 2 chunks (144 KB) a thread.
 * Not counted in GX_MAX_MEMORY while kept. Off under sanitizers, which
 * find a use after a pool only when its memory is freed (tests/mutate.sh);
 * -DGXR_CHUNKCACHE=0 turns it off by hand. */
static const char runtime_chunkcache[] =
	"#ifndef GXR_CHUNKCACHE\n"
	"#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)\n"
	"#define GXR_CHUNKCACHE 0\n"
	"#elif defined(__has_feature)\n"
	"#if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer) || __has_feature(memory_sanitizer)\n"
	"#define GXR_CHUNKCACHE 0\n"
	"#endif\n"
	"#endif\n"
	"#ifndef GXR_CHUNKCACHE\n"
	"#define GXR_CHUNKCACHE 1\n"
	"#endif\n"
	"#endif\n"
	"struct gxr_chunkcache { struct gxr_chunk *c[2][4]; int n[2]; };\n"
	"static inline struct gxr_chunkcache *gxr_chunkcache(void)\n"
	"{\n"
	"\tstatic GXR_TLS struct gxr_chunkcache k;\n"
	"\treturn &k;\n"
	"}\n"
	"static inline int gxr_chunkclass(size_t cap) /* -1: not kept */\n"
	"{\n"
	"\treturn cap == 4096 ? 0 : cap == 65536 ? 1 : -1;\n"
	"}\n"
	"static void gxr_chunkcache_free(void)\n"
	"{\n"
	"\tstruct gxr_chunkcache *const k = gxr_chunkcache();\n"
	"\tint i;\n"
	"\tfor (i = 0; i < 2; i++)\n"
	"\t\twhile (k->n[i])\n"
	"\t\t\tfree(k->c[i][--k->n[i]]);\n"
	"}\n";
/* the hash key (maps): one per process */
static const char runtime_seed[] =
	"static uint64_t gxr_seed[2]; /* the hash key: random per process (and the same in every thread) */\n"
	"static void gxr_seed_init(void)\n"
	"{\n"
	"\tconst char *e = getenv(\"GX_HASH_SEED\"); /* testing: the same key every run */\n"
	"\tFILE *f;\n"
	"\tif (e && *e) {\n"
	"\t\tchar *end;\n"
	"\t\tuint64_t n = strtoull(e, &end, 0), z;\n"
	"\t\tif (*end) {\n"
	"\t\t\tfputs(\"GX_HASH_SEED: not a number\\n\", stderr);\n"
	"\t\t\texit(2);\n"
	"\t\t}\n"
	"\t\tz = n + UINT64_C(0x9e3779b97f4a7c15); /* splitmix64, twice */\n"
	"\t\tz = (z ^ (z >> 30)) * UINT64_C(0xbf58476d1ce4e5b9);\n"
	"\t\tz = (z ^ (z >> 27)) * UINT64_C(0x94d049bb133111eb);\n"
	"\t\tgxr_seed[0] = (z ^ (z >> 31)) | 1;\n"
	"\t\tz += UINT64_C(0x9e3779b97f4a7c15);\n"
	"\t\tz = (z ^ (z >> 30)) * UINT64_C(0xbf58476d1ce4e5b9);\n"
	"\t\tz = (z ^ (z >> 27)) * UINT64_C(0x94d049bb133111eb);\n"
	"\t\tgxr_seed[1] = z ^ (z >> 31);\n"
	"\t\treturn;\n"
	"\t}\n"
	"\tf = fopen(\"/dev/urandom\", \"rb\");\n"
	"\tif (!f || fread(gxr_seed, sizeof gxr_seed, 1, f) != 1) { /* addresses, at least */\n"
	"\t\tgxr_seed[0] = (uint64_t)(uintptr_t)&f ^ UINT64_C(0x9e3779b97f4a7c15);\n"
	"\t\tgxr_seed[1] = (uint64_t)(uintptr_t)gxr_seed * UINT64_C(0xbf58476d1ce4e5b9);\n"
	"\t}\n"
	"\tif (f)\n"
	"\t\tfclose(f);\n"
	"\tgxr_seed[0] |= 1; /* never 0: seeded */\n"
	"}\n"
	;
static const char runtime_seed2[] =
	"/* a new random key (never GX_HASH_SEED's): a map that switches to SipHash */\n"
	"static void gxr_seed_fresh(uint64_t *k)\n"
	"{\n"
	"\tFILE *f = fopen(\"/dev/urandom\", \"rb\");\n"
	"\tif (!f || fread(k, 2 * sizeof *k, 1, f) != 1) { /* the process's key, mixed: not worse than it */\n"
	"\t\tk[0] = gxr_seed[0] * UINT64_C(0xbf58476d1ce4e5b9) ^ (uint64_t)(uintptr_t)&f;\n"
	"\t\tk[1] = gxr_seed[1] * UINT64_C(0x94d049bb133111eb) ^ (uint64_t)(uintptr_t)k;\n"
	"\t}\n"
	"\tif (f)\n"
	"\t\tfclose(f);\n"
	"}\n"
	"/* GX_MAX_MEMORY (bytes, or with K M G): a panic when the arenas would hold\n"
	" * more, counted in chunks (all arenas, and what maps and channels own) */\n"
	"static size_t gxr_mem_limit(void)\n"
	"{\n"
	"\tstatic int read;\n"
	"\tstatic size_t limit;\n"
	"\tif (!read) {\n"
	"\t\tconst char *v = getenv(\"GX_MAX_MEMORY\"), *p = v;\n"
	"\t\tsize_t n = 0;\n"
	"\t\tfor (; p && *p >= '0' && *p <= '9'; p++)\n"
	"\t\t\tn = n > (SIZE_MAX - 9) / 10 ? SIZE_MAX : n * 10 + (size_t)(*p - '0');\n"
	"\t\tif (p && (*p == 'K' || *p == 'M' || *p == 'G') && !p[1]) {\n"
	"\t\t\tint k = *p == 'K' ? 10 : *p == 'M' ? 20 : 30;\n"
	"\t\t\tn = n > SIZE_MAX >> k ? SIZE_MAX : n << k;\n"
	"\t\t\tp++;\n"
	"\t\t}\n"
	"\t\tif (v && (p == v || *p)) {\n"
	"\t\t\tfprintf(stderr, \"GX_MAX_MEMORY=%s: not a size (bytes, or a number and K, M or G)\\n\", v);\n"
	"\t\t\texit(2);\n"
	"\t\t}\n"
	"\t\tlimit = n;\n"
	"\t\tread = 1;\n"
	"\t}\n"
	"\treturn limit;\n"
	"}\n"
	"static size_t gxr_mem_used; /* chunk bytes held, all threads */\n"
	"static size_t gxr_mem_peak; /* its high-water mark, for GX_STATS */\n"
	"static inline size_t gxr_mem_add(size_t n)\n"
	"{\n"
	"#if GXR_THREADS\n"
	"\tsize_t r = __atomic_add_fetch(&gxr_mem_used, n, __ATOMIC_RELAXED), p = __atomic_load_n(&gxr_mem_peak, __ATOMIC_RELAXED);\n"
	"\twhile (r > p && !__atomic_compare_exchange_n(&gxr_mem_peak, &p, r, 1, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {\n"
	"\t}\n"
	"#else\n"
	"\tsize_t r = gxr_mem_used += n;\n"
	"\tif (r > gxr_mem_peak)\n"
	"\t\tgxr_mem_peak = r;\n"
	"#endif\n"
	"\treturn r;\n"
	"}\n"

	"/* a's next chunk, for n bytes (rounded): out of line, so that gxr_alloc's\n"
	" * bump inlines (binary trees: 149 -> 98 ms) */\n"
	"static void gxr_alloc_chunk(struct gxr_arena *a, size_t n, int line)\n"
	"{\n"
	"\tsize_t base = a->exact ? 0 : a->chunks ? 65536 : a->pool ? 4096 : 1024; /* a task's or the program's first chunk is small: an idle task keeps it */\n"
	"\tsize_t cap = n > base ? n : base;\n"
	;
/* gxc -P: chunks double, up to GXR_PROV_CHUNK, so the check's lookup walks
 * few of them (it is linear in an arena's chunks) */
static const char runtime_chunk_grow[] =
	"#define GXR_PROV_CHUNK ((size_t)1 << 26)\n"
	"\t/* gxc -P: twice the last chunk, so that the check walks few */\n"
	"\tif (!a->exact && a->chunks && a->chunks->cap >= base && cap < GXR_PROV_CHUNK) {\n"
	"\t\tconst size_t twice = a->chunks->cap < GXR_PROV_CHUNK / 2 ? 2 * a->chunks->cap : GXR_PROV_CHUNK;\n"
	"\t\tif (cap < twice)\n"
	"\t\t\tcap = twice;\n"
	"\t}\n";
/* the rest of gxr_alloc_chunk */
static const char runtime_seed3[] =
	"\tstruct gxr_chunk *c;\n"
	"\tconst int k = gxr_chunkclass(cap);\n"
	"\tsize_t lim;\n"
	"\tif (cap > SIZE_MAX - sizeof *c)\n"
	"\t\tgxr_panic(line, \"allocation too large\");\n"
	"\tif (gxr_mem_add(sizeof *c + cap) > (lim = gxr_mem_limit()) && lim)\n"
	"\t\tgxr_panic(line, \"memory limit exceeded (GX_MAX_MEMORY)\");\n"
	"\tif (k >= 0 && gxr_chunkcache()->n[k])\n"
	"\t\tc = gxr_chunkcache()->c[k][--gxr_chunkcache()->n[k]];\n"
	"\telse\n"
	"\t\tc = malloc(sizeof *c + cap);\n"
	"\tif (!c)\n"
	"\t\tgxr_panic(line, \"out of memory\");\n"
	"\tc->next = a->chunks;\n"
	"\tc->cap = cap;\n"
	"\ta->chunks = c;\n"
	"\ta->next = (char *)c->data;\n"
	"\ta->left = cap;\n"
	"\tGXR_POISON(c->data, cap); /* handed out by gxr_alloc, a piece at a time */\n"
	"}\n"
	"static inline void *gxr_alloc(size_t n, int line)\n"
	"{\n"
	"\tstruct gxr_arena *a = gxr_cur;\n"
	"\tchar *p;\n"
	"\tif (n > SIZE_MAX - GXR_ALIGN)\n"
	"\t\tgxr_panic(line, \"allocation too large\");\n"
	"\tn = (n + GXR_ALIGN - 1) & ~(size_t)(GXR_ALIGN - 1);\n"
	"\tif (n == 0)\n"
	"\t\tn = GXR_ALIGN;\n"
	"#if GXR_ASAN\n"
	"\t{\n"
	"\t\tconst size_t asked = n; /* (rounded: an overrun within the rounding goes unseen) */\n"
	"\t\tn += GXR_REDZONE;\n"
	"\t\tif (a->left < n)\n"
	"\t\t\tgxr_alloc_chunk(a, n, line);\n"
	"\t\tp = a->next;\n"
	"\t\ta->next += n;\n"
	"\t\ta->left -= n;\n"
	"\t\tGXR_UNPOISON(p, asked);\n"
	"\t\treturn p;\n"
	"\t}\n"
	"#endif\n"
	"\tif (a->left < n)\n"
	"\t\tgxr_alloc_chunk(a, n, line);\n"
	"\tp = a->next;\n"
	"\ta->next += n;\n"
	"\ta->left -= n;\n"
	"\treturn p;\n"
	"}\n";

/* GX_STATS (after runtime_seed: gxr_mem_peak) */
static const char runtime_stats[] =
	"/* n bytes for people: B, KB, MB or GB (of 1024) */\n"
	"static void gxr_size_text(char *out, size_t size, double n)\n"
	"{\n"
	"\tconst char *u[] = { \"B\", \"KB\", \"MB\", \"GB\" };\n"
	"\tint i = 0;\n"
	"\twhile (n >= 1024 && i < 3) {\n"
	"\t\tn /= 1024;\n"
	"\t\ti++;\n"
	"\t}\n"
	"\tsnprintf(out, size, i ? \"%.1f %s\" : \"%.0f %s\", n, u[i]);\n"
	"}\n"
	"static size_t gxr_hash_switches; /* maps that went from the fast hash to SipHash */\n"
	"/* GX_STATS=1 (gx run -m): at exit, on stderr, the memory the arenas and\n"
	" * owners held at most and still hold (what GX_MAX_MEMORY counts), and the\n"
	" * process's peak resident memory where the system tells it */\n"
	"static void gxr_stats(void)\n"
	"{\n"
	"\tconst char *v = getenv(\"GX_STATS\");\n"
	"\tchar a[32], b[32];\n"
	"\tif (!v || !*v || (v[0] == '0' && !v[1]))\n"
	"\t\treturn;\n"
	"\tfflush(stdout);\n"
	"\tgxr_size_text(a, sizeof a, (double)gxr_mem_peak);\n"
	"\tgxr_size_text(b, sizeof b, (double)gxr_mem_used);\n"
	"\tfprintf(stderr, \"gx: memory: peak %s in arenas and owners, %s at exit\", a, b);\n"
	"#if GXR_POSIX\n"
	"\t{\n"
	"\t\tstruct rusage ru;\n"
	"\t\tif (getrusage(RUSAGE_SELF, &ru) == 0) {\n"
	"#ifdef __APPLE__\n"
	"\t\t\tgxr_size_text(a, sizeof a, (double)ru.ru_maxrss); /* bytes there */\n"
	"#else\n"
	"\t\t\tgxr_size_text(a, sizeof a, (double)ru.ru_maxrss * 1024); /* KB on Linux and the BSDs */\n"
	"#endif\n"
	"\t\t\tfprintf(stderr, \"; peak RSS %s\", a);\n"
	"\t\t}\n"
	"\t}\n"
	"#endif\n"
	"\tfputc('\\n', stderr);\n"
	"\tif (gxr_hash_switches)\n"
	"\t\tfprintf(stderr, \"gx: %zu maps switched to SipHash (long probes)\\n\", gxr_hash_switches);\n"
	"}\n";

/* Allocating in a given arena, and which arena a slice records */
static const char runtime_alloc[] =
	"static inline void *gxr_alloc_in(struct gxr_arena *a, size_t n, int line)\n"
	"{\n"
	"\tstruct gxr_arena *const sv = gxr_cur;\n"
	"\tvoid *p;\n"
	"\tgxr_cur = a;\n"
	"\tp = gxr_alloc(n, line);\n"
	"\tgxr_cur = sv;\n"
	"\treturn p;\n"
	"}\n"
	"/* Storage that push and extend allocate (the only slices with cap > len)\n"
	" * starts with a word saying how far it was written: a push writes in place\n"
	" * only there, so a copy that is behind never overwrites what another copy\n"
	" * or a view sees (it reallocates) */\n"
	"static inline size_t *gxr_used(void *elems)\n"
	"{\n"
	"\treturn (size_t *)(void *)((char *)elems - sizeof(size_t));\n"
	"}\n"
	"/* What a slice records as its arena: a pool, else NULL (the global arena,\n"
	" * a worker's, a map's or channel's own storage), where growth then goes\n"
	" * where the compiler chose */\n"
	"static inline struct gxr_arena *gxr_pool_of(struct gxr_arena *a)\n"
	"{\n"
	"\treturn a->pool ? a : NULL;\n"
	"}\n"
	"/* a 64-bit index as a size_t: negative or past SIZE_MAX (on a 32-bit target)\n"
	" * becomes larger than any length, so the bounds check panics; with a 64-bit\n"
	" * size_t the conversion alone does that */\n"
	"#if SIZE_MAX >= UINT64_MAX\n"
	"#define gxr_ix_u(i) ((size_t)(i))\n"
	"#define gxr_ix_s(i) ((size_t)(i))\n"
	"#else\n"
	"static inline size_t gxr_ix_u(uint64_t i) { return i > SIZE_MAX ? SIZE_MAX : (size_t)i; }\n"
	"static inline size_t gxr_ix_s(int64_t i) { return i < 0 || (uint64_t)i > SIZE_MAX ? SIZE_MAX : (size_t)i; }\n"
	"#endif\n"
	"static inline uint8_t gxr_str_at(gxr_str s, size_t i, int line)\n"
	"{\n"
	"\tif (i >= s.len)\n"
	"\t\tgxr_panic_idx(line, \"string index\", i, s.len);\n"
	"\treturn (uint8_t)s.ptr[i];\n"
	"}\n"
	"static inline gxr_str gxr_str_slice(gxr_str s, size_t lo, size_t hi, int line)\n"
	"{\n"
	"\tif (lo > hi || hi > s.len)\n"
	"\t\tgxr_panic_sub(line, \"string slice\", lo, hi, s.len);\n"
	"\treturn (gxr_str){ s.ptr + lo, hi - lo };\n"
	"}\n"
	"static inline gxr_str gxr_str_from(gxr_str s, size_t lo, int line)\n"
	"{\n"
	"\treturn gxr_str_slice(s, lo, s.len, line);\n"
	"}\n"
	"static inline gxr_str gxr_str_cat(gxr_str a, gxr_str b, int line)\n"
	"{\n"
	"\tchar *p;\n"
	"\tif (a.len > PTRDIFF_MAX - 1 || b.len > PTRDIFF_MAX - 1 - a.len) /* no object is larger */\n"
	"\t\tgxr_panic(line, \"string too long\");\n"
	"\tp = gxr_alloc(a.len + b.len + 1, line);\n"
	"\tmemcpy(p, a.ptr, a.len);\n"
	"\tmemcpy(p + a.len, b.ptr, b.len);\n"
	"\tp[a.len + b.len] = '\\0';\n"
	"\treturn (gxr_str){ p, a.len + b.len };\n"
	"}\n"
	"static inline bool gxr_str_eq(gxr_str a, gxr_str b)\n"
	"{\n"
	"\treturn a.len == b.len && memcmp(a.ptr, b.ptr, a.len) == 0;\n"
	"}\n"
	"static inline char *gxr_str_cstr(gxr_str s, int line)\n"
	"{\n"
	"\tchar *p;\n"
	"\tif (s.ptr[s.len] == '\\0')\n"
	"\t\treturn (char *)s.ptr;\n"
	"\tp = gxr_alloc(s.len + 1, line);\n"
	"\tmemcpy(p, s.ptr, s.len);\n"
	"\tp[s.len] = '\\0';\n"
	"\treturn p;\n"
	"}\n"
	"static inline gxr_str gxr_str_from_cn(const char *p, size_t n, int line)\n"
	"{\n"
	"\tchar *s;\n"
	"\tif (!p && n)\n"
	"\t\tgxr_panic(line, \"string(p, n) of a NULL C pointer\");\n"
	"\tif (n > PTRDIFF_MAX - 1) /* no object is larger */\n"
	"\t\tgxr_panic(line, \"string(p, n): a negative or too large length\");\n"
	"\ts = gxr_alloc(n + 1, line);\n"
	"\tif (n)\n"
	"\t\tmemcpy(s, p, n);\n"
	"\ts[n] = '\\0';\n"
	"\treturn (gxr_str){ s, n };\n"
	"}\n"
	"static inline gxr_str gxr_cview(const char *p, size_t n, int line)\n"
	"{\n"
	"\tif (n > PTRDIFF_MAX - 1)\n"
	"\t\tgxr_panic(line, \"cview(p, n): a negative or too large length\");\n"
	"\treturn (gxr_str){ p, n };\n"
	"}\n"
	"static inline gxr_str gxr_str_from_c(const char *p, int line)\n"
	"{\n"
	"\tif (!p)\n"
	"\t\tgxr_panic(line, \"string() of a NULL C pointer\");\n"
	"\treturn (gxr_str){ p, strlen(p) };\n"
	"}\n"
	;
/* stdout: print, println and flush; apart so that no literal outgrows what C99 requires */
static const char runtime_stdout[] =
	"/* flush(): the first error since the last call, which it clears; the exit\n"
	" * message still reports it, as GNU's does */\n"
	"static inline int gxr_flush_take(void)\n"
	"{\n"
	"\tif (fflush(stdout) == EOF)\n"
	"\t\tgxr_wfail();\n"
	"#if (defined(__GNUC__) || defined(__clang__)) && !defined(__TINYC__)\n"
	"\treturn __atomic_exchange_n(&gxr_wpend, 0, __ATOMIC_RELAXED);\n"
	"#else\n"
	"\t{\n\t\tint e = gxr_wpend;\n\t\tgxr_wpend = 0;\n\t\treturn e;\n\t}\n"
	"#endif\n"
	"}\n"
	"static inline void gxr_print(gxr_str s)\n"
	"{\n"
	"\tif (fwrite(s.ptr, 1, s.len, stdout) != s.len)\n"
	"\t\tgxr_wfail();\n"
	"}\n"
	"/* s and a newline in one write, so lines from several threads don't mix */\n"
	"static int gxr_putline(FILE *f, gxr_str s)\n"
	"{\n"
	"\tchar buf[1024], *p = buf;\n"
	"\tsize_t n = s.len + 1, w;\n"
	"\tif (n > sizeof buf && !(p = malloc(n)))\n"
	"\t\treturn fwrite(s.ptr, 1, s.len, f) == s.len && fputc('\\n', f) != EOF ? 0 : -1;\n"
	"\tif (s.len)\n"
	"\t\tmemcpy(p, s.ptr, s.len);\n"
	"\tp[s.len] = '\\n';\n"
	"\tw = fwrite(p, 1, n, f);\n"
	"\tif (p != buf)\n"
	"\t\tfree(p);\n"
	"\treturn w == n ? 0 : -1;\n"
	"}\n"
	"static inline void gxr_println(gxr_str s)\n"
	"{\n"
	"\tif (gxr_putline(stdout, s) != 0)\n"
	"\t\tgxr_wfail();\n"
	"}\n";

/* Pools: a stack of arenas. gxr_cur is where allocations go; a pool block
 * pushes a fresh arena and frees it on every way out. GX_POOL_DEBUG=1
 * poisons freed pool memory and never reuses it, so escapes show up loudly. */
static const char runtime_pool[] =
	"static void gxr_chunks_free(struct gxr_chunk *c, int poison)\n"
	"{\n"
	"\twhile (c) {\n"
	"\t\tstruct gxr_chunk *next = c->next;\n"
	"\t\tGXR_UNPOISON(c->data, c->cap);\n"
	"\t\tif (poison) {\n"
	"\t\t\tmemset(c->data, 0xa5, c->cap);\n"
	"\t\t\tGXR_POISON(c->data, c->cap); /* kept: a use of it trips ASan too */\n"
	"\t\t} else {\n"
	"\t\t\tgxr_mem_add(-(sizeof *c + c->cap)); /* wraps: subtracts */\n"
	"\t\t\tfree(c);\n"
	"\t\t}\n"
	"\t\tc = next;\n"
	"\t}\n"
	"}\n"
	"/* a pool's chunks: kept for the next pool (see gxr_chunkcache) or freed */\n"
	"static void gxr_chunks_keep(struct gxr_chunk *c, int poison)\n"
	"{\n"
	"\tstruct gxr_chunkcache *const k = gxr_chunkcache();\n"
	"\tif (poison || !GXR_CHUNKCACHE) {\n"
	"\t\tgxr_chunks_free(c, poison);\n"
	"\t\treturn;\n"
	"\t}\n"
	"\twhile (c) {\n"
	"\t\tstruct gxr_chunk *next = c->next;\n"
	"\t\tconst int i = gxr_chunkclass(c->cap);\n"
	"\t\tgxr_mem_add(-(sizeof *c + c->cap)); /* wraps: subtracts */\n"
	"\t\tif (i >= 0 && k->n[i] < (i ? 2 : 4))\n"
	"\t\t\tk->c[i][k->n[i]++] = c;\n"
	"\t\telse\n"
	"\t\t\tfree(c);\n"
	"\t\tc = next;\n"
	"\t}\n"
	"}\n"
	"static int gxr_pool_debug(void)\n"
	"{\n"
	"\tstatic int debug = -1;\n"
	"\tif (debug < 0)\n"
	"#ifdef GXR_NO_POOL_DEBUG /* the analyzer's build (tests/analyze.sh): the quarantine keeps chunks on purpose */\n"
	"\t\tdebug = 0;\n"
	"#else\n"
	"\t\tdebug = getenv(\"GX_POOL_DEBUG\") != NULL;\n"
	"#endif\n"
	"\treturn debug;\n"
	"}\n"
	"static void gxr_cleanups_run(struct gxr_arena *a)\n"
	"{\n"
	"\tstruct gxr_cleanup *c;\n"
	"\tfor (c = a->cleanups; c; c = c->next)\n"
	"\t\tc->fn(c->p);\n"
	"\ta->cleanups = NULL;\n"
	"}\n"
	"void gxr_arena_free(void); /* for C hosts embedding G functions */\n"
	"void gxr_arena_free(void)\n"
	"{\n"
	"\tgxr_cleanups_run(&gxr_global);\n"
	"\tgxr_chunks_free(gxr_global.chunks, 0);\n"
	"\tgxr_global.chunks = NULL;\n"
	"\tgxr_global.next = NULL;\n"
	"\tgxr_global.left = 0;\n"
	"\tgxr_chunkcache_free();\n"
	"}\n"
	"static inline void gxr_pool_enter(struct gxr_arena *a)\n"
	"{\n"
	"\ta->chunks = NULL;\n"
	"\ta->next = NULL;\n"
	"\ta->left = 0;\n"
	"\ta->up = gxr_cur;\n"
	"\ta->cleanups = NULL;\n"
	"\ta->exact = 0;\n"
	"\ta->pool = 1;\n"
	"\tgxr_cur = a;\n"
	"}\n"
	"static inline void gxr_pool_leave(struct gxr_arena *a)\n"
	"{\n"
	"\tif (gxr_cur != a)\n"
	"\t\tgxr_panic(0, \"pool stack out of order (a pool left through C?)\");\n"
	"\tgxr_cleanups_run(a);\n"
	"\tgxr_chunks_keep(a->chunks, gxr_pool_debug());\n"
	"\tgxr_cur = a->up;\n"
	"}\n"
	"/* print(\"...${x}...\") formats and joins here; the next print reuses the\n"
	" * memory (one small chunk per thread is kept) */\n"
	"static GXR_TLS struct gxr_arena gxr_scratch;\n"
	"static inline void gxr_scratch_enter(void)\n"
	"{\n"
	"\tgxr_scratch.up = gxr_cur;\n"
	"\tgxr_cur = &gxr_scratch;\n"
	"}\n"
	"static inline void gxr_scratch_leave(void)\n"
	"{\n"
	"\tstruct gxr_arena *const a = &gxr_scratch;\n"
	"\tgxr_cur = a->up;\n"
	"\tif (a->chunks && (a->chunks->next || a->chunks->cap > 65536)) { /* a long line */\n"
	"\t\tgxr_chunks_free(a->chunks, 0);\n"
	"\t\ta->chunks = NULL;\n"
	"\t}\n"
	"\ta->next = a->chunks ? (char *)a->chunks->data : NULL;\n"
	"\ta->left = a->chunks ? a->chunks->cap : 0;\n"
	"\tif (a->chunks)\n"
	"\t\tGXR_POISON(a->chunks->data, a->chunks->cap); /* the last line's text: gone */\n"
	"}\n"
	"int gxr_arena_chunks(void); /* for tests: chunks held by all live arenas */\n"
	"int gxr_arena_chunks(void)\n"
	"{\n"
	"\tconst struct gxr_arena *a;\n"
	"\tconst struct gxr_chunk *c;\n"
	"\tint n = 0;\n"
	"\tfor (a = gxr_cur; a; a = a->up)\n"
	"\t\tfor (c = a->chunks; c; c = c->next)\n"
	"\t\t\tn++;\n"
	"\treturn n;\n"
	"}\n"
	"/* run fn(p) when the current arena is freed (maps free their tables) */\n"
	"static inline void gxr_on_free(void (*fn)(void *), void *p, int line)\n"
	"{\n"
	"\tstruct gxr_cleanup *c = gxr_alloc(sizeof *c, line);\n"
	"\tc->fn = fn;\n"
	"\tc->p = p;\n"
	"\tc->next = gxr_cur->cleanups;\n"
	"\tgxr_cur->cleanups = c;\n"
	"}\n"
	"static inline void *gxr_xmalloc(size_t n, int line)\n"
	"{\n"
	"\tvoid *p = malloc(n ? n : 1);\n"
	"\tif (!p)\n"
	"\t\tgxr_panic(line, \"out of memory\");\n"
	"\treturn p;\n"
	"}\n"
	"static inline void *gxr_dup(const void *v, size_t n, int line) /* &S{...} */\n"
	"{\n"
	"\tvoid *p = gxr_alloc(n, line);\n"
	"\tmemcpy(p, v, n);\n"
	"\treturn p;\n"
	"}\n"
	"static inline gxr_str gxr_copy_str(gxr_str s, int line)\n"
	"{\n"
	"\tchar *p;\n"
	"\tif (s.len > SIZE_MAX / 2) /* never true; tells gcc the memcpy below is bounded */\n"
	"\t\tgxr_panic(line, \"string too large\");\n"
	"\tp = gxr_alloc(s.len + 1, line);\n"
	"\tif (s.len)\n"
	"\t\tmemcpy(p, s.ptr, s.len);\n"
	"\tp[s.len] = '\\0';\n"
	"\treturn (gxr_str){ p, s.len };\n"
	"}\n"
	"static inline gxr_str gxr_kept_str(gxr_str v, int line)\n"
	"{\n"
	"\tstruct gxr_arena *const s = gxr_cur;\n"
	"\tif (s->up)\n"
	"\t\tgxr_cur = s->up;\n"
	"\tv = gxr_copy_str(v, line);\n"
	"\tgxr_cur = s;\n"
	"\treturn v;\n"
	"}\n";

/* an entry's block: sizes and copies (gxr_osize_X, gxr_place_X) */
static const char runtime_place[] =
	"/* what gxr_alloc(n) takes: n rounded up (gxr_osize_X sum these) */\n"
	"static inline size_t gxr_osize_round(size_t n)\n"
	"{\n"
	"\treturn n ? (n + GXR_ALIGN - 1) & ~(size_t)(GXR_ALIGN - 1) : GXR_ALIGN;\n"
	"}\n"
	"static inline size_t gxr_osize_str(const gxr_str *s) /* gxr_copy_str's */\n"
	"{\n"
	"\treturn gxr_osize_round(s->len + 1);\n"
	"}\n"
	"static inline void gxr_place_str(gxr_str *s, char **p)\n"
	"{\n"
	"\tchar *d = *p;\n"
	"\tif (s->len)\n"
	"\t\tmemcpy(d, s->ptr, s->len);\n"
	"\td[s->len] = '\\0';\n"
	"\ts->ptr = d;\n"
	"\t*p += gxr_osize_round(s->len + 1);\n"
	"}\n";

/* gxc -P: the chain from a task's arenas to its spawner's */
static const char runtime_prov0[] =
	"/* gxc -P: a task's arenas end at its own (up is NULL: a task's value is\n"
	" * copied no further, gxr_kept_str). The arenas the group was opened in\n"
	" * outlive the task, and are reached through this chain: a node per task,\n"
	" * from the running one to the first. Switched with the task. */\n"
	"struct gxr_prov_out { const struct gxr_arena *task, *outer; const struct gxr_prov_out *up; };\n"
	"static inline const struct gxr_prov_out **gxr_prov_outs(void)\n"
	"{\n"
	"\tstatic GXR_TLS const struct gxr_prov_out *o;\n"
	"\treturn &o;\n"
	"}\n"
	"/* the arena outside a: a->up, or for a task's the group's */\n"
	"static inline const struct gxr_arena *gxr_prov_up(const struct gxr_arena *a)\n"
	"{\n"
	"\tconst struct gxr_prov_out *o;\n"
	"\tif (a->up)\n"
	"\t\treturn a->up;\n"
	"\tfor (o = *gxr_prov_outs(); o; o = o->up)\n"
	"\t\tif (o->task == a)\n"
	"\t\t\treturn o->outer;\n"
	"\treturn NULL;\n"
	"}\n";

/* gxc -P: provenance checks on stores (emitted only with -P) */
static const char runtime_prov[] =
	"/* gxc -P: every checked store panics unless what it stores lives at least as\n"
	" * long as where it is stored (the escape rules, checked at run time). Pools\n"
	" * freed under GX_POOL_DEBUG=1 (kept, poisoned) are remembered, so a pointer\n"
	" * into one is caught too. Debug only: each lookup walks the chunks. */\n"
	"struct gxr_prov_dead { const struct gxr_chunk *c; struct gxr_prov_dead *next; };\n"
	"/* no file-scope objects: tidy drops unused functions, and a variable only\n"
	" * they named would be left behind, unused */\n"
	"static inline struct gxr_prov_dead **gxr_prov_deads(void)\n"
	"{\n"
	"\tstatic GXR_TLS struct gxr_prov_dead *d;\n"
	"\treturn &d;\n"
	"}\n"
	"static inline const struct gxr_arena *gxr_prov_freed(void) /* the owner of a freed pool's memory */\n"
	"{\n"
	"\tstatic struct gxr_arena a;\n"
	"\treturn &a;\n"
	"}\n"
	"static inline int gxr_prov_in(const struct gxr_chunk *c, uintptr_t u)\n"
	"{\n"
	"\tfor (; c; c = c->next)\n"
	"\t\tif (u >= (uintptr_t)c->data && u <= (uintptr_t)c->data + c->cap)\n"
	"\t\t\treturn 1;\n"
	"\treturn 0;\n"
	"}\n"
	"/* the arena p points into: one of this thread's live ones (the pool stack\n"
	" * and, in a task, its spawners'; the global arena), gxr_prov_freed(), or\n"
	" * NULL (static data, C memory, a stack, what maps, cells and channels own:\n"
	" * not checked) */\n"
	"static inline const struct gxr_arena *gxr_prov_owner(const void *p)\n"
	"{\n"
	"\tconst uintptr_t u = (uintptr_t)p;\n"
	"\tconst struct gxr_arena *a;\n"
	"\tconst struct gxr_prov_dead *d;\n"
	"\tif (!p)\n"
	"\t\treturn NULL;\n"
	"\tfor (a = gxr_cur; a; a = gxr_prov_up(a))\n"
	"\t\tif (gxr_prov_in(a->chunks, u))\n"
	"\t\t\treturn a;\n"
	"\tif (gxr_prov_in(gxr_global.chunks, u))\n"
	"\t\treturn &gxr_global;\n"
	"\tfor (d = *gxr_prov_deads(); d; d = d->next)\n"
	"\t\tif (gxr_prov_in(d->c, u))\n"
	"\t\t\treturn gxr_prov_freed();\n"
	"\treturn NULL;\n"
	"}\n"
;
/* gxc -P, continued (one string would pass what C99 compilers must take) */
static const char runtime_prov2[] =
	"/* this thread's locals whose address is taken, innermost first, each\n"
	" * with the arena current where it was declared: a store through a\n"
	" * pointer into one is checked against that arena */\n"
	"#define GXR_PROV 1 /* the task runtime switches the list with the task */\n"
	"struct gxr_prov_local { const char *lo; size_t n; const struct gxr_arena *a; struct gxr_prov_local *up; };\n"
	"static inline struct gxr_prov_local **gxr_prov_locals(void)\n"
	"{\n"
	"\tstatic GXR_TLS struct gxr_prov_local *l;\n"
	"\treturn &l;\n"
	"}\n"
	"static inline void gxr_prov_push(struct gxr_prov_local *l, const void *p, size_t n, const struct gxr_arena *a)\n"
	"{\n"
	"\tl->lo = (const char *)p;\n"
	"\tl->n = n;\n"
	"\tl->a = a;\n"
	"\tl->up = *gxr_prov_locals();\n"
	"\t*gxr_prov_locals() = l;\n"
	"}\n"
	"static inline const struct gxr_arena *gxr_prov_local(const void *p)\n"
	"{\n"
	"\tconst struct gxr_prov_local *l;\n"
	"\tfor (l = *gxr_prov_locals(); l; l = l->up)\n"
	"\t\tif ((uintptr_t)p >= (uintptr_t)l->lo && (uintptr_t)p < (uintptr_t)l->lo + l->n)\n"
	"\t\t\treturn l->a;\n"
	"\treturn NULL;\n"
	"}\n"
	"/* a target's arena with bit 0 set: the target is a local (on the stack),\n"
	" * the only place a local's address may be stored */\n"
	"static inline const struct gxr_arena *gxr_prov_stack(const struct gxr_arena *a)\n"
	"{\n"
	"\treturn a ? (const struct gxr_arena *)((uintptr_t)a | 1) : NULL;\n"
	"}\n"
	"/* a group's arena with bit 1 set: the destination is a task's argument,\n"
	" * which may be the address of a local the group can't outlive */\n"
	"static inline const struct gxr_arena *gxr_prov_task(const struct gxr_arena *a)\n"
	"{\n"
	"\treturn (const struct gxr_arena *)((uintptr_t)a | 2);\n"
	"}\n"
	"static inline const struct gxr_arena *gxr_prov_heap(const struct gxr_arena *a)\n"
	"{\n"
	"\treturn (const struct gxr_arena *)((uintptr_t)a & ~(uintptr_t)3);\n"
	"}\n"
	"static inline int gxr_prov_depth(const struct gxr_arena *a)\n"
	"{\n"
	"\tint n = 0;\n"
	"\tfor (; a && a->up; a = a->up)\n"
	"\t\tn++;\n"
	"\treturn n;\n"
	"}\n"
	"/* the arena a store's target lives in; else fallback (for a local: the arena\n"
	" * current where it was declared; NULL: unknown, not checked) */\n"
	"static inline const struct gxr_arena *gxr_prov_dst(const void *target, const struct gxr_arena *fallback, int line)\n"
	"{\n"
	"\tconst struct gxr_arena *a = gxr_prov_owner(target);\n"
	"\tif (a == gxr_prov_freed())\n"
	"\t\tgxr_panic(line, \"provenance: a store into a pool already freed\");\n"
	"\tif (!a && (a = gxr_prov_local(target)) != NULL)\n"
	"\t\treturn gxr_prov_stack(a);\n"
	"\treturn a ? a : fallback;\n"
	"}\n"
	"/* while a return is checked: the locals list as it was when the\n"
	" * function was entered; a local on it (the caller's, or older) may be\n"
	" * returned, a pointer parameter's as local as the argument */\n"
	"static inline struct gxr_prov_local **gxr_prov_floor(void)\n"
	"{\n"
	"\tstatic GXR_TLS struct gxr_prov_local *f;\n"
	"\treturn &f;\n"
	"}\n"
	"static inline int gxr_prov_older(const void *p)\n"
	"{\n"
	"\tconst struct gxr_prov_local *l;\n"
	"\tfor (l = *gxr_prov_floor(); l; l = l->up)\n"
	"\t\tif ((uintptr_t)p >= (uintptr_t)l->lo && (uintptr_t)p < (uintptr_t)l->lo + l->n)\n"
	"\t\t\treturn 1;\n"
	"\treturn 0;\n"
	"}\n"
;
/* gxc -P, the check of one pointer */
static const char runtime_prov3[] =
	"/* p, stored into memory of dst, must be in dst or an arena under it */\n"
	"static inline void gxr_prov_p(const struct gxr_arena *dst, const void *p, int line)\n"
	"{\n"
	"\tconst struct gxr_arena *src, *a;\n"
	"\tchar msg[160];\n"
	"\tconst int stack = ((uintptr_t)dst & 1) != 0;\n"
	"\tconst int task = ((uintptr_t)dst & 2) != 0;\n"
	"\tif (!p)\n"
	"\t\treturn;\n"
	"\tdst = gxr_prov_heap(dst);\n"
	"\tsrc = gxr_prov_owner(p);\n"
	"\tif (task && !src && (a = gxr_prov_local(p)) != NULL) {\n"
	"\t\t/* declared in an arena under the group's: it dies first. One of the\n"
	"\t\t * group's arena or an older one may be given, so a local of a block\n"
	"\t\t * inside the taskgroup passes: a local is tied to an arena only */\n"
	"\t\tfor (a = a->up; a; a = a->up)\n"
	"\t\t\tif (a == dst)\n"
	"\t\t\t\tgxr_panic(line, \"provenance: a local's address given to a task that may outlive it\");\n"
	"\t\treturn;\n"
	"\t}\n"
	"\tif (!src && !stack && gxr_prov_local(p) && !gxr_prov_older(p))\n"
	"\t\tgxr_panic(line, \"provenance: a local's address stored outside local variables\");\n"
	"\tif (src == gxr_prov_freed())\n"
	"\t\tgxr_panic(line, \"provenance: stored a pointer into a pool already freed\");\n"
	"\tif (!dst || !src || src == &gxr_global)\n"
	"\t\treturn;\n"
	"\tfor (a = dst; a; a = gxr_prov_up(a))\n"
	"\t\tif (a == src)\n"
	"\t\t\treturn;\n"
	"\tif (!gxr_prov_depth(src)) /* not a pool, not the global arena: a task's or a thread's */\n"
	"\t\tgxr_panic(line, \"provenance: a value made in a task (or thread) stored where it outlives it\");\n"
	"\tsnprintf(msg, sizeof msg, \"provenance: a value made in a pool (depth %d) stored where it outlives the pool (depth %d)\",\n"
	"\t         gxr_prov_depth(src), gxr_prov_depth(dst));\n"
	"\tgxr_panic(line, msg);\n"
	"}\n"
	"static inline void gxr_prov_leave(struct gxr_arena *a)\n"
	"{\n"
	"\tconst struct gxr_chunk *const c = a->chunks;\n"
	"\tgxr_pool_leave(a);\n"
	"\tif (c && gxr_pool_debug()) { /* kept, not freed: remember whose they were */\n"
	"\t\tstruct gxr_prov_dead *d = malloc(sizeof *d);\n"
	"\t\tif (!d)\n"
	"\t\t\tgxr_panic(0, \"out of memory\");\n"
	"\t\td->c = c;\n"
	"\t\td->next = *gxr_prov_deads();\n"
	"\t\t*gxr_prov_deads() = d;\n"
	"\t}\n"
	"}\n"
;

/* Formatting for "${...}". Floats print the shortest text that round-trips
 * (Go's rule); NaN/Inf are spelled like Go so all libcs agree.
 * GXR_OPAQUE hides what the compiler knows about a value: gcc 14 at -O2
 * bounds snprintf's result from the range it infers for a float (its
 * printf-return-value pass), and for "%.*g" that bound can be wrong (it
 * misses the trailing zeros %g drops: -0.9 is 4 characters, the bound said
 * at least 8), so the copy of the text ran past it (make difffuzz,
 * nightly 2026-10-31). Through a volatile, the value's range is unknown. */
static const char runtime_fmt[] =
	"#ifndef GXR_OPAQUE\n"
	"#define GXR_OPAQUE(T, x) do { volatile T gxr_opaque_ = (x); (x) = gxr_opaque_; } while (0)\n"
	"#endif\n"
	"static inline gxr_str gxr_str_buf(const char *buf, int n, size_t cap, int line)\n"
	"{\n"
	"\tchar *p;\n"
	"\tif (n < 0 || (size_t)n >= cap)\n"
	"\t\tgxr_panic(line, \"formatting failed\");\n"
	"\tp = gxr_alloc((size_t)n + 1, line);\n"
	"\tmemcpy(p, buf, (size_t)n);\n"
	"\tp[n] = '\\0';\n"
	"\treturn (gxr_str){ p, (size_t)n };\n"
	"}\n"
	/* integers digit by digit: a program that builds keys spent a fifth of
	 * its time in snprintf (tests/corpus/LOG-lru.md) */
	"static inline gxr_str gxr_fmt_int(uint64_t m, int neg, int line)\n"
	"{\n"
	"\tchar buf[24];\n"
	"\tint i = (int)sizeof buf;\n"
	"\tdo {\n"
	"\t\tbuf[--i] = (char)('0' + m % 10);\n"
	"\t\tm /= 10;\n"
	"\t} while (m);\n"
	"\tif (neg)\n"
	"\t\tbuf[--i] = '-';\n"
	"\treturn gxr_str_buf(buf + i, (int)sizeof buf - i, sizeof buf - (size_t)i + 1, line);\n"
	"}\n"
	"static inline gxr_str gxr_fmt_i64(int64_t v, int line)\n"
	"{\n"
	"\treturn v < 0 ? gxr_fmt_int((uint64_t)0 - (uint64_t)v, 1, line) : gxr_fmt_int((uint64_t)v, 0, line);\n"
	"}\n"
	"static inline gxr_str gxr_fmt_u64(uint64_t v, int line)\n"
	"{\n"
	"\treturn gxr_fmt_int(v, 0, line);\n"
	"}\n"
	"static inline gxr_str gxr_fmt_bool(bool b)\n"
	"{\n"
	"\treturn b ? (gxr_str){ \"true\", 4 } : (gxr_str){ \"false\", 5 };\n"
	"}\n"
	"static inline gxr_str gxr_fmt_f64(double v, int line)\n"
	"{\n"
	"\tchar buf[32];\n"
	"\tint prec, n = 0;\n"
	"\tGXR_OPAQUE(double, v);\n"
	"\tif (v != v)\n"
	"\t\treturn (gxr_str){ \"NaN\", 3 };\n"
	"\tif (v > DBL_MAX)\n"
	"\t\treturn (gxr_str){ \"+Inf\", 4 };\n"
	"\tif (v < -DBL_MAX)\n"
	"\t\treturn (gxr_str){ \"-Inf\", 4 };\n"
	"\tfor (prec = 15; prec <= 17; prec++) {\n"
	"\t\tn = snprintf(buf, sizeof buf, \"%.*g\", prec, v);\n"
	"\t\tif (n < 0 || (size_t)n >= sizeof buf || strtod(buf, NULL) == v)\n"
	"\t\t\tbreak;\n"
	"\t}\n"
	"\treturn gxr_str_buf(buf, n, sizeof buf, line);\n"
	"}\n"
	"static inline gxr_str gxr_fmt_f32(float v, int line)\n"
	"{\n"
	"\tchar buf[32];\n"
	"\tint prec, n = 0;\n"
	"\tGXR_OPAQUE(float, v);\n"
	"\tif (v != v)\n"
	"\t\treturn (gxr_str){ \"NaN\", 3 };\n"
	"\tif (v > FLT_MAX)\n"
	"\t\treturn (gxr_str){ \"+Inf\", 4 };\n"
	"\tif (v < -FLT_MAX)\n"
	"\t\treturn (gxr_str){ \"-Inf\", 4 };\n"
	"\tfor (prec = 6; prec <= 9; prec++) {\n"
	"\t\tn = snprintf(buf, sizeof buf, \"%.*g\", prec, (double)v);\n"
	"\t\tif (n < 0 || (size_t)n >= sizeof buf || strtof(buf, NULL) == v)\n"
	"\t\t\tbreak;\n"
	"\t}\n"
	"\treturn gxr_str_buf(buf, n, sizeof buf, line);\n"
	"}\n"
	"static inline gxr_str gxr_str_join(int n, const gxr_str *parts, int line)\n"
	"{\n"
	"\tsize_t total = 0, off = 0;\n"
	"\tchar *p;\n"
	"\tint i;\n"
	"\tfor (i = 0; i < n; i++) {\n"
	"\t\tif (parts[i].len > SIZE_MAX - 1 - total)\n"
	"\t\t\tgxr_panic(line, \"string too long\");\n"
	"\t\ttotal += parts[i].len;\n"
	"\t}\n"
	"\tp = gxr_alloc(total + 1, line);\n"
	"\tfor (i = 0; i < n; i++) {\n"
	"\t\tif (parts[i].len) /* an empty string may have no pointer */\n"
	"\t\t\tmemcpy(p + off, parts[i].ptr, parts[i].len);\n"
	"\t\toff += parts[i].len;\n"
	"\t}\n"
	"\tp[total] = '\\0';\n"
	"\treturn (gxr_str){ p, total };\n"
	"}\n";

/* ${x:spec}: digits in a base (sign and magnitude, like decimal), fixed or
 * exponent floats, and padding to a width counted in UTF-8 characters. */
static const char runtime_spec[] =
	"#ifndef GXR_OPAQUE\n"
	"#define GXR_OPAQUE(T, x) do { volatile T gxr_opaque_ = (x); (x) = gxr_opaque_; } while (0)\n"
	"#endif\n"
	"static inline int gxr_str_cmp(gxr_str a, gxr_str b)\n"
	"{\n"
	"\tint c = a.len && b.len ? memcmp(a.ptr, b.ptr, a.len < b.len ? a.len : b.len) : 0;\n"
	"\treturn c ? c : (a.len > b.len) - (a.len < b.len);\n"
	"}\n"
	"static inline gxr_str gxr_fmt_radix(uint64_t m, int neg, unsigned base, int upper, int line)\n"
	"{\n"
	"\tconst char *dig = upper ? \"0123456789ABCDEF\" : \"0123456789abcdef\";\n"
	"\tchar buf[66];\n"
	"\tint i = (int)sizeof buf;\n"
	"\tdo {\n"
	"\t\tbuf[--i] = dig[m % base];\n"
	"\t\tm /= base;\n"
	"\t} while (m);\n"
	"\tif (neg)\n"
	"\t\tbuf[--i] = '-';\n"
	"\treturn gxr_str_buf(buf + i, (int)sizeof buf - i, sizeof buf - (size_t)i + 1, line);\n"
	"}\n"
	"static inline gxr_str gxr_fmt_radix_i64(int64_t v, unsigned base, int upper, int line)\n"
	"{\n"
	"\treturn v < 0 ? gxr_fmt_radix((uint64_t)0 - (uint64_t)v, 1, base, upper, line)\n"
	"\t             : gxr_fmt_radix((uint64_t)v, 0, base, upper, line);\n"
	"}\n"
	"static inline gxr_str gxr_fmt_radix_u64(uint64_t v, unsigned base, int upper, int line)\n"
	"{\n"
	"\treturn gxr_fmt_radix(v, 0, base, upper, line);\n"
	"}\n"
	"static inline gxr_str gxr_fmt_fixed(double v, int prec, int exp, int line)\n"
	"{\n"
	"\tchar *p;\n"
	"\tint n;\n"
	"\tGXR_OPAQUE(double, v);\n"
	"\tGXR_OPAQUE(int, prec);\n"
	"\tif (v != v)\n"
	"\t\treturn (gxr_str){ \"NaN\", 3 };\n"
	"\tif (v > DBL_MAX)\n"
	"\t\treturn (gxr_str){ \"+Inf\", 4 };\n"
	"\tif (v < -DBL_MAX)\n"
	"\t\treturn (gxr_str){ \"-Inf\", 4 };\n"
	"\tif (exp)\n"
	"\t\tn = snprintf(NULL, 0, \"%.*e\", prec, v);\n"
	"\telse\n"
	"\t\tn = snprintf(NULL, 0, \"%.*f\", prec, v);\n"
	"\tif (n < 0)\n"
	"\t\tgxr_panic(line, \"formatting failed\");\n"
	"\tp = gxr_alloc((size_t)n + 1, line);\n"
	"\tif (exp)\n"
	"\t\tsnprintf(p, (size_t)n + 1, \"%.*e\", prec, v);\n"
	"\telse\n"
	"\t\tsnprintf(p, (size_t)n + 1, \"%.*f\", prec, v);\n"
	"\treturn (gxr_str){ p, (size_t)n };\n"
	"}\n"
	"static inline gxr_str gxr_pad(gxr_str s, int width, int left, int zero, int line)\n"
	"{\n"
	"\tsize_t chars = 0, i, k, pad;\n"
	"\tchar *p;\n"
	"\tfor (i = 0; i < s.len; i++)\n"
	"\t\tif (((unsigned char)s.ptr[i] & 0xC0) != 0x80)\n"
	"\t\t\tchars++;\n"
	"\tif (chars >= (size_t)width)\n"
	"\t\treturn s;\n"
	"\tpad = (size_t)width - chars;\n"
	"\tp = gxr_alloc(s.len + pad + 1, line);\n"
	"\tk = s.len && (s.ptr[0] == '-' || s.ptr[0] == '+');\n"
	"\tif (left) {\n"
	"\t\tmemcpy(p, s.ptr, s.len);\n"
	"\t\tmemset(p + s.len, ' ', pad);\n"
	"\t} else if (zero && k < s.len && s.ptr[k] != 'N' && s.ptr[k] != 'I') { /* not NaN, Inf */\n"
	"\t\tmemcpy(p, s.ptr, k);\n"
	"\t\tmemset(p + k, '0', pad);\n"
	"\t\tmemcpy(p + k + pad, s.ptr + k, s.len - k);\n"
	"\t} else {\n"
	"\t\tmemset(p, ' ', pad);\n"
	"\t\tmemcpy(p + pad, s.ptr, s.len);\n"
	"\t}\n"
	"\tp[s.len + pad] = '\\0';\n"
	"\treturn (gxr_str){ p, s.len + pad };\n"
	"}\n";

/* #maphash fast: a keyed hash of wyhash's design (multiply and fold, by
 * Wang Yi; written from its description), several times faster than
 * SipHash-1-3 on short keys, weaker against chosen collisions; the seed is
 * the process's random one. The 128-bit product is split by hand where the
 * compiler has no __int128 (tcc). Emitted before runtime_map, which then
 * leaves SipHash out. */
static const char runtime_maphash_fast[] =
	"static inline uint64_t gxr_mum(uint64_t a, uint64_t b) /* the 128-bit product's halves, xored */\n"
	"{\n"
	"#if defined(__SIZEOF_INT128__)\n"
	"\t__uint128_t r = (__uint128_t)a * b;\n"
	"\treturn (uint64_t)r ^ (uint64_t)(r >> 64);\n"
	"#else\n"
	"\tuint64_t ha = a >> 32, la = (uint32_t)a, hb = b >> 32, lb = (uint32_t)b;\n"
	"\tuint64_t hh = ha * hb, hl = ha * lb, lh = la * hb, ll = la * lb;\n"
	"\tuint64_t t = ll + (hl << 32), lo = t + (lh << 32);\n"
	"\tuint64_t c = (t < ll) + (lo < t);\n"
	"\treturn lo ^ (hh + (hl >> 32) + (lh >> 32) + c);\n"
	"#endif\n"
	"}\n"
	"static inline uint64_t gxr_r8(const unsigned char *p) { uint64_t v; memcpy(&v, p, 8); return v; }\n"
	"static inline uint64_t gxr_r4(const unsigned char *p) { uint32_t v; memcpy(&v, p, 4); return v; }\n"
	"static uint64_t gxr_fast_bytes(const void *key, size_t n)\n"
	"{\n"
	"\tconst unsigned char *p = key;\n"
	"\tconst uint64_t s0 = UINT64_C(0xa0761d6478bd642f), s1 = UINT64_C(0xe7037ed1a0b428db);\n"
	"\tconst uint64_t s2 = UINT64_C(0x8ebc6af09c88c6e3), s3 = UINT64_C(0x589965cc75374cc3);\n"
	"\tuint64_t seed = gxr_seed[0] ^ gxr_mum(gxr_seed[1] ^ s0, s1), a, b;\n"
	"\tsize_t i = n;\n"
	"\tif (n <= 16) {\n"
	"\t\tif (n >= 4) {\n"
	"\t\t\ta = gxr_r4(p) << 32 | gxr_r4(p + ((n >> 3) << 2));\n"
	"\t\t\tb = gxr_r4(p + n - 4) << 32 | gxr_r4(p + n - 4 - ((n >> 3) << 2));\n"
	"\t\t} else if (n) {\n"
	"\t\t\ta = (uint64_t)p[0] << 16 | (uint64_t)p[n >> 1] << 8 | p[n - 1];\n"
	"\t\t\tb = 0;\n"
	"\t\t} else {\n"
	"\t\t\ta = b = 0;\n"
	"\t\t}\n"
	"\t} else {\n"
	"\t\tif (i > 48) {\n"
	"\t\t\tuint64_t x = seed, y = seed;\n"
	"\t\t\tdo {\n"
	"\t\t\t\tseed = gxr_mum(gxr_r8(p) ^ s1, gxr_r8(p + 8) ^ seed);\n"
	"\t\t\t\tx = gxr_mum(gxr_r8(p + 16) ^ s2, gxr_r8(p + 24) ^ x);\n"
	"\t\t\t\ty = gxr_mum(gxr_r8(p + 32) ^ s3, gxr_r8(p + 40) ^ y);\n"
	"\t\t\t\tp += 48;\n"
	"\t\t\t\ti -= 48;\n"
	"\t\t\t} while (i > 48);\n"
	"\t\t\tseed ^= x ^ y;\n"
	"\t\t}\n"
	"\t\twhile (i > 16) {\n"
	"\t\t\tseed = gxr_mum(gxr_r8(p) ^ s1, gxr_r8(p + 8) ^ seed);\n"
	"\t\t\tp += 16;\n"
	"\t\t\ti -= 16;\n"
	"\t\t}\n"
	"\t\ta = gxr_r8(p + i - 16); /* the last 16 bytes (n > 16: inside the key) */\n"
	"\t\tb = gxr_r8(p + i - 8);\n"
	"\t}\n"
	"\treturn gxr_mum(s1 ^ n, gxr_mum(a ^ s1, b ^ seed));\n"
	"}\n";

/* the map core, for programs with maps (emit_map_ops: the typed wrappers) */
static const char runtime_map[] =
	"/* ---- maps ----\n"
	" * Entries in insertion order: keys and vals are arrays of ksize / vsize bytes,\n"
	" * dead marks deleted entries, n are used and live of them alive. index is an\n"
	" * open-addressing table of entry + 1 in the low 40 bits and the top 24 bits\n"
	" * of the key's hash above them (0: empty, GXR_TOMB: a deleted entry's slot):\n"
	" * a probe compares those bits before it loads a key. At most half full;\n"
	" * growing compacts. The arrays are malloc'd and\n"
	" * the map owns its entries: kown[x] / vown[x] are the chunks holding copies\n"
	" * of a key's / value's strings and slices. The header lives in the arena\n"
	" * the map was made in, whose freeing frees the rest. Hashes are keyed per\n"
	" * process (SipHash-1-3 for bytes), so keys can't be chosen to collide;\n"
	" * iteration follows insertion, never the hash. */\n"
	"#define GXR_TOMB ((size_t)-1)\n"
	"#define GXR_IMASK (((size_t)1 << 40) - 1) /* an index word: tag above, entry + 1 below */\n"
	"#define GXR_STORE_CLASSES 9\n"
	"struct gxr_map { size_t n, live, cap, slots; void *keys, *vals; bool *dead; size_t *index;\n"
	"\tvoid *tab; /* a hash map's keys, vals, dead, index, kown, vown: one block (NULL: a slab's, each its own) */\n"
	"\tstruct gxr_arena *home; /* the pool the map was made in, else NULL: its owned blocks (the store classes) come from it, and it frees them */\n"
	"\tstruct gxr_chunk **kown, **vown;\n"
	"\t/* a slab (no hash): entry x is slot x; keys[x] its handle (free: the next one) */\n"
	"\tuint32_t *freel, base; size_t nfree, fcap;\n"
	"\t/* blocks its entries gave back, by size (16 << k bytes), for the next ones */\n"
	"\tstruct gxr_chunk *spare[GXR_STORE_CLASSES]; size_t nspare;\n"
	"\tsize_t tbytes; /* the malloc'd arrays above, counted (gxr_map_tables) */\n"
	"\tuint64_t seed[2]; bool sip; /* adaptive hashing: the key (the process's, then the map's own after it switched to SipHash) */ };\n"
	"/* a map type: its sizes, key hash and equality, copies of what it owns */\n"
	"struct gxr_mapkind {\n"
	"\tsize_t ksize, vsize;\n"
	"\tuint64_t (*hash)(const void *k, const struct gxr_map *m);\n"
	"\tbool (*eq)(const void *a, const void *b);\n"
	"\tvoid (*ownk)(void *k, char **p); /* copy what it owns to *p on (gxr_place_X) */\n"
	"\tvoid (*ownv)(void *v, char **p);\n"
	"\tsize_t (*sizek)(const void *k); /* the bytes ownk / ownv take */\n"
	"\tsize_t (*sizev)(const void *v);\n"
	"};\n"

	"#define GXR_ROTL(x, b) ((x) << (b) | (x) >> (64 - (b)))\n"
	"#define GXR_SIPROUND do { \\\n"
	"\tv0 += v1; v1 = GXR_ROTL(v1, 13); v1 ^= v0; v0 = GXR_ROTL(v0, 32); \\\n"
	"\tv2 += v3; v3 = GXR_ROTL(v3, 16); v3 ^= v2; \\\n"
	"\tv0 += v3; v3 = GXR_ROTL(v3, 21); v3 ^= v0; \\\n"
	"\tv2 += v1; v1 = GXR_ROTL(v1, 17); v1 ^= v2; v2 = GXR_ROTL(v2, 32); \\\n"
	"} while (0)\n"
	"#if !GXR_MAPHASH_FAST\n"
	"/* SipHash-1-3, Rust's HashMap hash (words in native byte order: still a\n"
	" * keyed hash) under key k; #maphash fast leaves it out (runtime_maphash_fast) */\n"
	"static uint64_t gxr_sip_bytes(const void *p, size_t n, const uint64_t *k)\n"
	"{\n"
	"\tconst unsigned char *s = p;\n"
	"\tuint64_t v0 = k[0] ^ UINT64_C(0x736f6d6570736575), v1 = k[1] ^ UINT64_C(0x646f72616e646f6d);\n"
	"\tuint64_t v2 = k[0] ^ UINT64_C(0x6c7967656e657261), v3 = k[1] ^ UINT64_C(0x7465646279746573);\n"
	"\tuint64_t m, b = (uint64_t)n << 56;\n"
	"\tsize_t i, j;\n"
	"\tfor (i = 0; i + 8 <= n; i += 8) {\n"
	"\t\tmemcpy(&m, s + i, 8);\n"
	"\t\tv3 ^= m;\n"
	"\t\tGXR_SIPROUND;\n"
	"\t\tv0 ^= m;\n"
	"\t}\n"
	"\tfor (j = 0; i + j < n; j++)\n"
	"\t\tb |= (uint64_t)s[i + j] << 8 * j;\n"
	"\tv3 ^= b;\n"
	"\tGXR_SIPROUND;\n"
	"\tv0 ^= b;\n"
	"\tv2 ^= 0xff;\n"
	"\tGXR_SIPROUND;\n"
	"\tGXR_SIPROUND;\n"
	"\tGXR_SIPROUND;\n"
	"\treturn v0 ^ v1 ^ v2 ^ v3;\n"
	"}\n"
	"#endif\n"
	;
static const char runtime_map_hash[] =
	"/* #maphash adaptive (the default): a map hashes with the fast hash until a\n"
	" * probe runs too long (gxr_map_slot_put), then, for good, with SipHash under a\n"
	" * key of its own (m->sip, m->seed) */\n"
	"#ifndef GXR_MAPHASH_FAST\n#define GXR_MAPHASH_FAST 0\n#endif\n"
	"#ifndef GXR_MAPHASH_SIP\n#define GXR_MAPHASH_SIP 0\n#endif\n"
	"#define GXR_ADAPT (!GXR_MAPHASH_FAST && !GXR_MAPHASH_SIP)\n"
	"#if GXR_MAPHASH_FAST\n"
	"#define gxr_hash_bytes(p, n, m) ((void)(m), gxr_fast_bytes(p, n))\n"
	"#elif GXR_MAPHASH_SIP\n"
	"#define gxr_hash_bytes(p, n, m) ((void)(m), gxr_sip_bytes(p, n, gxr_seed))\n"
	"#else\n"
	"#define gxr_hash_bytes(p, n, m) ((m)->sip ? gxr_sip_bytes(p, n, (m)->seed) : gxr_fast_bytes(p, n))\n"
	"#endif\n"
	"/* integers and addresses: a keyed bijection (murmur3's finalizer) */\n"
	"static inline uint64_t gxr_hash_word(uint64_t x, const struct gxr_map *m)\n"
	"{\n"
	"\t(void)m;\n\tx ^= GXR_ADAPT ? m->seed[0] : gxr_seed[0];\n"
	"\tx ^= x >> 33;\n"
	"\tx *= UINT64_C(0xff51afd7ed558ccd);\n"
	"\tx ^= x >> 33;\n"
	"\tx *= UINT64_C(0xc4ceb9fe1a85ec53);\n"
	"\treturn x ^ x >> 33;\n"
	"}\n";
static const char runtime_map_borrow[] =
	"/* The blocks entries own their strings and slices in: one per key or\n"
	" * value, sized in advance (sizek, sizev), of 16 << k bytes up to 4 KB,\n"
	" * taken from and given back to the map's spare ones (larger: malloc'd\n"
	" * and freed). At most live + 8 are kept; they count in GX_MAX_MEMORY.\n"
	" * GX_POOL_DEBUG and sanitizers free (and poison) instead. */\n"
	"static inline int gxr_store_class(size_t cap) /* -1: not kept */\n"
	"{\n"
	"\tsize_t c = 16;\n"
	"\tint k = 0;\n"
	"\twhile (c < cap && k < GXR_STORE_CLASSES - 1) {\n"
	"\t\tc <<= 1;\n"
	"\t\tk++;\n"
	"\t}\n"
	"\treturn c == cap ? k : -1;\n"
	"}\n"
	"static void gxr_store_put(struct gxr_map *m, struct gxr_chunk *c)\n"
	"{\n"
	"\tconst int poison = gxr_pool_debug();\n"
	"\twhile (c) {\n"
	"\t\tstruct gxr_chunk *next = c->next;\n"
	"\t\tconst int k = gxr_store_class(c->cap);\n"
	"\t\tif (m->home && k >= 0) { /* the home pool's memory: reused, or poisoned and left to the pool */\n"
	"\t\t\tif (GXR_CHUNKCACHE && !poison) {\n"
	"\t\t\t\tc->next = m->spare[k];\n"
	"\t\t\t\tm->spare[k] = c;\n"
	"\t\t\t\tm->nspare++;\n"
	"\t\t\t} else {\n"
	"\t\t\t\tc->next = NULL;\n"
	"\t\t\t\tgxr_chunks_free(c, 1);\n"
	"\t\t\t}\n"
	"\t\t} else if (GXR_CHUNKCACHE && !poison && k >= 0 && m->nspare < m->live + 8) {\n"
	"\t\t\tc->next = m->spare[k];\n"
	"\t\t\tm->spare[k] = c;\n"
	"\t\t\tm->nspare++;\n"
	"\t\t} else {\n"
	"\t\t\tc->next = NULL;\n"
	"\t\t\tgxr_chunks_free(c, poison);\n"
	"\t\t}\n"
	"\t\tc = next;\n"
	"\t}\n"
	"}\n"
	"/* A borrow names one entry of a map, read in place: a loop's k and v\n"
	" * (renamed each iteration) or x := m[k] (to the end of its block). The\n"
	" * entry's strings and slices live in chunks the map frees when the entry\n"
	" * is overwritten or deleted; while a borrow names them they are only\n"
	" * marked, and freed when the last borrow naming them lets go. Nothing\n"
	" * else is held: a borrow holds at most its own entry. Per thread: only\n"
	" * the thread that may change a map frees its entries. */\n"
	"struct gxr_borrow { struct gxr_map *m; struct gxr_chunk *c[2]; bool dropped[2]; bool loop, linked;\n"
	"\tstruct gxr_borrow *prev, *next; };\n"
	"static GXR_TLS struct gxr_borrow *gxr_borrows;\n"
	"/* c, which m no longer refers to: freed, unless a borrow names it */\n"
	"/* GX_BORROW_TRAP=1 (TESTING 8): an entry dropped while\n"
	" * a loop over its map reads it in place is reported, and the program\n"
	" * stops: under the marks, the compiler refuses such a loop body */\n"
	"static void gxr_borrow_trap(struct gxr_map *m)\n"
	"{\n"
	"\tstatic int on = -1;\n"
	"\tstruct gxr_borrow *b;\n"
	"\tif (on < 0)\n"
	"\t\ton = getenv(\"GX_BORROW_TRAP\") != NULL;\n"
	"\tfor (b = gxr_borrows; on && b; b = b->next)\n"
	"\t\tif (b->m == m && b->loop) {\n"
	"\t\t\tfflush(stdout);\n"
	"\t\t\tfprintf(stderr, \"gx: GX_BORROW_TRAP: a map changed while a loop over it reads it in place\\n\");\n"
	"\t\t\tabort();\n"
	"\t\t}\n"
	"}\n"
	"static void gxr_map_drop(struct gxr_map *m, struct gxr_chunk *c)\n"
	"{\n"
	"\tstruct gxr_borrow *b;\n"
	"\tint i, held = 0;\n"
	"\tif (!c)\n"
	"\t\treturn;\n"
	"\tfor (b = gxr_borrows; b; b = b->next)\n"
	"\t\tfor (i = 0; i < 2; i++)\n"
	"\t\t\tif (b->m == m && b->c[i] == c) {\n"
	"\t\t\t\tb->dropped[i] = true;\n"
	"\t\t\t\theld = 1;\n"
	"\t\t\t}\n"
	"\tif (!held)\n"
	"\t\tgxr_store_put(m, c);\n"
	"\telse\n"
	"\t\tgxr_borrow_trap(m);\n"
	"}\n"
	"static void gxr_borrow_enter(struct gxr_borrow *b, struct gxr_map *m)\n"
	"{\n"
	"\tb->m = m;\n"
	"\tb->c[0] = b->c[1] = NULL;\n"
	"\tb->dropped[0] = b->dropped[1] = false;\n"
	"\tb->loop = false;\n"
	"\tb->linked = true;\n"
	"\tb->prev = NULL;\n"
	"\tb->next = gxr_borrows;\n"
	"\tif (gxr_borrows)\n"
	"\t\tgxr_borrows->prev = b;\n"
	"\tgxr_borrows = b;\n"
	"}\n"
	"/* name entry x (its key's and value's chunks) */\n"
	"static inline void gxr_borrow_hold(struct gxr_borrow *b, size_t x)\n"
	"{\n"
	"\tb->c[0] = b->m->kown ? b->m->kown[x] : NULL;\n"
	"\tb->c[1] = b->m->vown ? b->m->vown[x] : NULL;\n"
	"}\n"
	"/* let go of the entry: what the map dropped meanwhile is freed, unless\n"
	" * another borrow still names it */\n"
	"static void gxr_borrow_release(struct gxr_borrow *b)\n"
	"{\n"
	"\tstruct gxr_borrow *o;\n"
	"\tint i;\n"
	"\tfor (i = 0; i < 2; i++) {\n"
	"\t\tif (b->dropped[i]) {\n"
	"\t\t\tfor (o = gxr_borrows; o; o = o->next)\n"
	"\t\t\t\tif (o != b && (o->c[0] == b->c[i] || o->c[1] == b->c[i]))\n"
	"\t\t\t\t\tbreak;\n"
	"\t\t\tif (!o)\n"
	"\t\t\t\tgxr_store_put(b->m, b->c[i]);\n"
	"\t\t}\n"
	"\t\tb->c[i] = NULL;\n"
	"\t\tb->dropped[i] = false;\n"
	"\t}\n"
	"}\n"
	;
static const char runtime_map_borrow2[] =
	"/* a borrowed let of entry x: a record only if the entry owns a block that\n"
	" * the map could free meanwhile; with none, the copy read out points at\n"
	" * nothing of the map's and there is nothing to hold */\n"
	"static inline void gxr_borrow_let(struct gxr_borrow *b, struct gxr_map *m, size_t x)\n"
	"{\n"
	"\tstruct gxr_chunk *k = m->kown ? m->kown[x] : NULL, *v = m->vown ? m->vown[x] : NULL;\n"
	"\tb->linked = false;\n"
	"\tif (!k && !v)\n"
	"\t\treturn;\n"
	"\tgxr_borrow_enter(b, m);\n"
	"\tb->c[0] = k;\n"
	"\tb->c[1] = v;\n"
	"}\n"
	"static void gxr_borrow_leave(struct gxr_borrow *b)\n"
	"{\n"
	"\tif (!b->linked)\n"
	"\t\treturn;\n"
	"\tgxr_borrow_release(b);\n"
	"\tif (b->prev)\n"
	"\t\tb->prev->next = b->next;\n"
	"\telse\n"
	"\t\tgxr_borrows = b->next;\n"
	"\tif (b->next)\n"
	"\t\tb->next->prev = b->prev;\n"
	"}\n";
static const char runtime_slab_find[] =
	"/* a slab's entry + 1 for handle h (slot << 32 | generation), or 0: stale (the\n"
	" * entry removed, its slot renamed) or foreign (another slab's: each starts its\n"
	" * generations at a number of its own). A free slot's generation is never\n"
	" * one handed out, so a match means the entry is there. */\n"
	"static inline size_t gxr_slab_find(const struct gxr_map *m, uint64_t h)\n"
	"{\n"
	"\tuint32_t slot = (uint32_t)(h >> 32);\n"
	"\treturn slot < m->n && ((const uint64_t *)m->keys)[slot] == h ? (size_t)slot + 1 : 0;\n"
	"}\n"
	"static void *gxr_xgrow(void *p, size_t n, size_t size, int line)\n"
	"{\n"
	"\tvoid *q = n > SIZE_MAX / size ? NULL : realloc(p, n * size);\n"
	"\tif (!q)\n"
	"\t\tgxr_panic(line, \"out of memory\");\n"
	"\treturn q;\n"
	"}\n";
static const char runtime_map_ops[] =
	"/* x's strings and slices copied into one block of m's (gxr_store_put) */\n"
	"static struct gxr_chunk *gxr_map_own(struct gxr_map *m, void (*place)(void *, char **),\n"
	"                                     size_t (*size)(const void *), void *x, int line)\n"
	"{\n"
	"\tconst size_t n = size(x);\n"
	"\tstruct gxr_chunk *c = NULL;\n"
	"\tchar *p = NULL;\n"
	"\tif (n) {\n"
	"\t\tsize_t cap = 16, lim;\n"
	"\t\tint k = 0;\n"
	"\t\twhile (cap < n && k < GXR_STORE_CLASSES - 1) {\n"
	"\t\t\tcap <<= 1;\n"
	"\t\t\tk++;\n"
	"\t\t}\n"
	"\t\tif (cap < n) {\n"
	"\t\t\tcap = n;\n"
	"\t\t\tk = -1;\n"
	"\t\t}\n"
	"\t\tif (k >= 0 && m->spare[k]) {\n"
	"\t\t\tc = m->spare[k];\n"
	"\t\t\tm->spare[k] = c->next;\n"
	"\t\t\tm->nspare--;\n"
	"\t\t} else if (m->home && k >= 0) { /* the home pool's own memory, not gxr_cur's: an inner pool may write here */\n"
	"\t\t\tc = gxr_alloc_in(m->home, sizeof *c + cap, line);\n"
	"\t\t\tc->cap = cap;\n"
	"\t\t} else {\n"
	"\t\t\tif (cap > SIZE_MAX - sizeof *c)\n"
	"\t\t\t\tgxr_panic(line, \"allocation too large\");\n"
	"\t\t\tif (gxr_mem_add(sizeof *c + cap) > (lim = gxr_mem_limit()) && lim)\n"
	"\t\t\t\tgxr_panic(line, \"memory limit exceeded (GX_MAX_MEMORY)\");\n"
	"\t\t\tif (!(c = malloc(sizeof *c + cap)))\n"
	"\t\t\t\tgxr_panic(line, \"out of memory\");\n"
	"\t\t\tc->cap = cap;\n"
	"\t\t}\n"
	"\t\tc->next = NULL;\n"
	"\t\tp = (char *)c->data;\n"
	"\t}\n"
	"\tplace(x, &p);\n"
	"\tif (p != (c ? (char *)c->data + n : NULL)) /* size and place disagree: a compiler bug */\n"
	"\t\tgxr_panic(line, \"internal error: an entry outgrew its block\");\n"
	"\treturn c;\n"
	"}\n"
	"/* the index slot for k: its entry (found), or the slot to insert at (the\n"
	" * first tombstone on the way, else the empty slot that ends the probe) */\n"
	"static inline size_t gxr_map_slot(const struct gxr_mapkind *t, const struct gxr_map *m, const void *k,\n"
	"                                  int *found, size_t *word, size_t *steps)\n"
	"{\n"
	"\tsize_t h = (size_t)t->hash(k, m), mask = m->slots - 1, i = h & mask, tomb = GXR_TOMB;\n"
	"\t*word = h & ~GXR_IMASK; /* the tag; the caller adds entry + 1 */\n"
	"\tfor (;; i = (i + 1) & mask) {\n"
	"\t\tsize_t x = m->index[i];\n"
	"\t\tif (x == GXR_TOMB) {\n"
	"\t\t\tif (tomb == GXR_TOMB)\n"
	"\t\t\t\ttomb = i;\n"
	"\t\t} else if (!x) {\n"
	"\t\t\t*found = 0;\n"
	"\t\t\tif (steps)\n"
	"\t\t\t\t*steps = (i - h) & mask; /* from the home slot */\n"
	"\t\t\treturn tomb != GXR_TOMB ? tomb : i;\n"
	"\t\t} else if (((x ^ h) & ~GXR_IMASK) == 0 && t->eq((const char *)m->keys + ((x & GXR_IMASK) - 1) * t->ksize, k)) {\n"
	"\t\t\t*found = 1;\n"
	"\t\t\tif (steps)\n"
	"\t\t\t\t*steps = (i - h) & mask; /* from the home slot */\n"
	"\t\t\treturn i;\n"
	"\t\t}\n"
	"\t}\n"
	"}\n"
	"/* m's arrays (keys, vals, dead, index, kown, vown, freel) now take now\n"
	" * bytes: counted with the arenas, for GX_MAX_MEMORY and GX_STATS (a slab's\n"
	" * entries are its vals) */\n"
	"static void gxr_map_tables(struct gxr_map *m, size_t now, int line)\n"
	"{\n"
	"\tsize_t was = m->tbytes, lim;\n"
	"\tm->tbytes = now;\n"
	"\tif (now <= was) {\n"
	"\t\tgxr_mem_add((size_t)0 - (was - now)); /* wraps: subtracts */\n"
	"\t\treturn;\n"
	"\t}\n"
	"\tif (gxr_mem_add(now - was) > (lim = gxr_mem_limit()) && lim)\n"
	"\t\tgxr_panic(line, \"memory limit exceeded (GX_MAX_MEMORY)\");\n"
	"}\n"
	"/* an entry's block at the end of its map: a home pool's own (a store class) is the pool's to free */\n"
	"static void gxr_blk_free(const struct gxr_map *m, struct gxr_chunk *c)\n"
	"{\n"
	"\tif (m->home && c && gxr_store_class(c->cap) >= 0)\n"
	"\t\treturn;\n"
	"\tgxr_chunks_free(c, gxr_pool_debug());\n"
	"}\n"
	"static void gxr_map_free(void *p)\n"
	"{\n"
	"\tstruct gxr_map *m = p;\n"
	"\tsize_t i;\n"
	"\tgxr_mem_add((size_t)0 - m->tbytes); /* wraps: subtracts */\n"
	"\tfor (i = 0; i < m->n; i++) {\n"
	"\t\tif (m->kown)\n"
	"\t\t\tgxr_blk_free(m, m->kown[i]);\n"
	"\t\tif (m->vown)\n"
	"\t\t\tgxr_blk_free(m, m->vown[i]);\n"
	"\t}\n"
	"\tfor (i = 0; !m->home && i < GXR_STORE_CLASSES; i++)\n"
	"\t\tgxr_chunks_free(m->spare[i], 0);\n"
	"\tif (m->tab) {\n"
	"\t\tfree(m->tab);\n"
	"\t} else {\n"
	"\t\tfree(m->kown);\n"
	"\t\tfree(m->vown);\n"
	"\t\tfree(m->keys);\n"
	"\t\tfree(m->vals);\n"
	"\t\tfree(m->dead);\n"
	"\t\tfree(m->index);\n"
	"\t}\n"
	"\tfree(m->freel);\n"
	"}\n"
	"static struct gxr_map *gxr_map_new(int line)\n"
	"{\n"
	"\tstruct gxr_map *m = gxr_alloc(sizeof *m, line);\n"
	"\tif (!gxr_seed[0])\n"
	"\t\tgxr_seed_init();\n"
	"\tmemset(m, 0, sizeof *m);\n"
	"\tm->home = gxr_pool_of(gxr_cur);\n"
	"\tm->seed[0] = gxr_seed[0]; /* the process's key, until the map switches (adaptive) */\n"
	"\tm->seed[1] = gxr_seed[1];\n"
	"\tgxr_on_free(gxr_map_free, m, line);\n"
	"\treturn m;\n"
	"}\n"
	;
/* (one string literal is at most 4095 bytes in ISO C: the rest of runtime_map_ops) */
static const char runtime_map_grow[] =
	"static inline size_t gxr_up16(size_t n) { return (n + 15) & ~(size_t)15; }\n"
	"/* a table up to this size is one block; a larger one keeps an array each: its mallocs\n"
	" * are rare, and one big block per doubling fragments the heap (the book: +17% memory) */\n"
	"#define GXR_TAB_MAX 16384\n"
	"static void gxr_map_grow(const struct gxr_mapkind *t, struct gxr_map *m, int line)\n"
	"{\n"
	"\t/* the first table is small: many maps hold a few entries (decoded objects) */\n"
	"\tsize_t cap = !m->cap ? 4 : m->live < 4 ? 8 : m->live * 2, slots = 8, i, j = 0;\n"
	"\tsize_t vo, io, ko, wo, dd, tot;\n"
	"\tchar *tab, *keys, *vals;\n"
	"\tbool *dead;\n"
	"\tsize_t *index;\n"
	"\tstruct gxr_chunk **kown = NULL, **vown = NULL;\n"
	"\tif (m->live > SIZE_MAX / 8 / (t->ksize + t->vsize + 2 * sizeof *index))\n"
	"\t\tgxr_panic(line, \"map too large\");\n"
	"\twhile (slots < cap * 2)\n"
	"\t\tslots *= 2;\n"
	"\t/* a small table is one block (a malloc and a free a map, not six): keys, vals, index,\n"
	"\t * kown, vown, dead, each at a multiple of 16 */\n"
	"\tvo = gxr_up16(cap * t->ksize);\n"
	"\tio = gxr_up16(vo + cap * t->vsize);\n"
	"\tko = gxr_up16(io + slots * sizeof *index);\n"
	"\two = gxr_up16(ko + (t->ownk ? cap * sizeof *kown : 0));\n"
	"\tdd = gxr_up16(wo + (t->ownv ? cap * sizeof *vown : 0));\n"
	"\ttot = dd + cap * sizeof *dead;\n"
	"\tif (tot <= GXR_TAB_MAX) {\n"
	"\t\ttab = gxr_xmalloc(tot, line);\n"
	"\t\tkeys = tab;\n"
	"\t\tvals = tab + vo;\n"
	"\t\tindex = (void *)(tab + io); /* (void *): the offsets are multiples of 16 */\n"
	"\t\tif (t->ownk)\n"
	"\t\t\tkown = (void *)(tab + ko);\n"
	"\t\tif (t->ownv)\n"
	"\t\t\tvown = (void *)(tab + wo);\n"
	"\t\tdead = (void *)(tab + dd);\n"
	"\t} else {\n"
	"\t\ttab = NULL;\n"
	"\t\tkeys = gxr_xmalloc(cap * t->ksize, line);\n"
	"\t\tvals = gxr_xmalloc(cap * t->vsize, line);\n"
	"\t\tdead = gxr_xmalloc(cap * sizeof *dead, line);\n"
	"\t\tindex = gxr_xmalloc(slots * sizeof *index, line);\n"
	"\t\tif (t->ownk)\n"
	"\t\t\tkown = gxr_xmalloc(cap * sizeof *kown, line);\n"
	"\t\tif (t->ownv)\n"
	"\t\t\tvown = gxr_xmalloc(cap * sizeof *vown, line);\n"
	"\t}\n"
	"\tfor (i = 0; i < m->n; i++)\n"
	"\t\tif (!m->dead[i]) {\n"
	"\t\t\tmemcpy(keys + j * t->ksize, (char *)m->keys + i * t->ksize, t->ksize);\n"
	"\t\t\tmemcpy(vals + j * t->vsize, (char *)m->vals + i * t->vsize, t->vsize);\n"
	"\t\t\tif (kown)\n"
	"\t\t\t\tkown[j] = m->kown[i];\n"
	"\t\t\tif (vown)\n"
	"\t\t\t\tvown[j] = m->vown[i];\n"
	"\t\t\tdead[j++] = false;\n"
	"\t\t}\n"
	"\tmemset(index, 0, slots * sizeof *index);\n"
	"\tif (m->tab) {\n"
	"\t\tfree(m->tab);\n"
	"\t} else {\n"
	"\t\tfree(m->keys);\n"
	"\t\tfree(m->vals);\n"
	"\t\tfree(m->dead);\n"
	"\t\tfree(m->index);\n"
	"\t\tfree(m->kown);\n"
	"\t\tfree(m->vown);\n"
	"\t}\n"
	"\tm->tab = tab;\n"
	"\tm->keys = keys;\n"
	"\tm->vals = vals;\n"
	"\tm->dead = dead;\n"
	"\tm->index = index;\n"
	"\tm->kown = kown;\n"
	"\tm->vown = vown;\n"
	"\tm->n = j;\n"
	"\tm->cap = cap;\n"

	"\tm->slots = slots;\n"
	"\tgxr_map_tables(m, cap * (t->ksize + t->vsize + sizeof *dead + (kown ? sizeof *kown : 0) + (vown ? sizeof *vown : 0)) +\n"
	"\t                       slots * sizeof *index, line);\n"
	"\tfor (i = 0; i < j; i++) {\n"
	"\t\tint f;\n"
	"\t\tsize_t w, s = gxr_map_slot(t, m, keys + i * t->ksize, &f, &w, NULL);\n"
	"\t\tindex[s] = w | (i + 1);\n"
	"\t}\n"
	"}\n";
static const char runtime_map_harden[] =
	"/* adaptive hashing: a probe longer than T = 32 + 4 log2(slots) steps (honest\n"
	" * keys at half load do that about once in 10^4 maps) means keys chosen to\n"
	" * collide. The map then rehashes everything with SipHash under a fresh key,\n"
	" * and stays that way. Only a put switches: a map being read may be shared. */\n"
	"#if GXR_ADAPT\n"
	"/* a put whose probe took steps > 32: the slot for k, after the switch if due */\n"
	"static __attribute__((noinline, cold)) size_t gxr_map_harden(const struct gxr_mapkind *t, struct gxr_map *m, const void *k,\n"
	"                                                      int *found, size_t *word, size_t steps, size_t s)\n"
	"{\n"
	"\tsize_t i, lim = 32, n;\n"
	"\tfor (n = m->slots; n > 1; n >>= 1)\n"
	"\t\tlim += 4;\n"
	"\tif (steps <= lim)\n"
	"\t\treturn s;\n"
	"\tgxr_seed_fresh(m->seed);\n"
	"\tm->sip = true;\n"
	"#if GXR_THREADS\n"
	"\t__atomic_add_fetch(&gxr_hash_switches, 1, __ATOMIC_RELAXED);\n"
	"#else\n"
	"\tgxr_hash_switches++;\n"
	"#endif\n"
	"\tmemset(m->index, 0, m->slots * sizeof *m->index); /* the tombstones go too */\n"
	"\tfor (i = 0; i < m->n; i++)\n"
	"\t\tif (!m->dead[i]) {\n"
	"\t\t\tint f;\n"
	"\t\t\tsize_t w, x = gxr_map_slot(t, m, (char *)m->keys + i * t->ksize, &f, &w, NULL);\n"
	"\t\t\tm->index[x] = w | (i + 1);\n"
	"\t\t}\n"
	"\treturn gxr_map_slot(t, m, k, found, word, NULL);\n"
	"}\n"
	"#endif\n";
static const char runtime_map_put[] =
	"/* entry x's value replaced by v */\n"
	"static inline void gxr_map_replace(const struct gxr_mapkind *t, struct gxr_map *m, size_t x, void *v, int line)\n"
	"{\n"
	"\tif (t->ownv) { /* copy first: v may be a view into the old entry */\n"
	"\t\tstruct gxr_chunk *const old = m->vown[x];\n"
	"\t\tm->vown[x] = gxr_map_own(m, t->ownv, t->sizev, v, line);\n"
	"\t\tgxr_map_drop(m, old);\n"
	"\t}\n"
	"\tmemcpy((char *)m->vals + x * t->vsize, v, t->vsize);\n"
	"}\n"
	"/* k and v: the caller's copies (owning rewrites their strings in place) */\n"
	"static inline void gxr_map_put(const struct gxr_mapkind *t, struct gxr_map *m, void *k, void *v, int line)\n"
	"{\n"
	"\tint found = 0;\n"
	"\tsize_t s = 0, x = 0, w = 0, steps = 0;\n"
	"\tif (!t->hash) { /* a slab: s[h] = v replaces the entry */\n"
	"\t\tif (!(x = gxr_slab_find(m, *(const uint64_t *)k)))\n"
	"\t\t\tgxr_panic(line, \"stale or foreign id\");\n"
	"\t\tx--;\n"
	"\t\tfound = 1;\n"
	"\t} else if (m->slots) {\n"
	"\t\ts = gxr_map_slot(t, m, k, &found, &w, &steps);\n"
	"\t\tif (found)\n"
	"\t\t\tx = (m->index[s] & GXR_IMASK) - 1;\n"
	"\t}\n"
	"\tif (found) {\n"
	"\t\tgxr_map_replace(t, m, x, v, line);\n"
	"\t\treturn;\n"
	"\t}\n"
	"\tif (m->n == m->cap) {\n"
	"\t\tgxr_map_grow(t, m, line);\n"
	"\t\ts = gxr_map_slot(t, m, k, &found, &w, &steps);\n"
	"\t}\n"
	"#if GXR_ADAPT\n"
	"\tif (__builtin_expect(steps > 32, 0) && !m->sip)\n"
	"\t\ts = gxr_map_harden(t, m, k, &found, &w, steps, s);\n"
	"#else\n"
	"\t(void)steps;\n"
	"#endif\n"
	"\tx = m->n++;\n"
	"\tif (t->ownk)\n"
	"\t\tm->kown[x] = gxr_map_own(m, t->ownk, t->sizek, k, line);\n"
	"\tif (t->ownv)\n"
	"\t\tm->vown[x] = gxr_map_own(m, t->ownv, t->sizev, v, line);\n"
	"\tmemcpy((char *)m->keys + x * t->ksize, k, t->ksize);\n"
	"\tmemcpy((char *)m->vals + x * t->vsize, v, t->vsize);\n"
	"\tm->dead[x] = false;\n"
	"\tm->index[s] = w | (x + 1);\n"
	"\tm->live++;\n"
	"}\n";
/* slab[T]: a map without a hash. Entry x is slot x (entries never move, so
 * a handle is checked and followed with one load: keys[slot] == h); a free
 * slot keeps in keys the handle of its next generation, which no handle
 * matches, and is on the free list. add() hands out handles (slot << 32 |
 * generation); remove() renames the slot (one step before its generations
 * would come round, it retires instead). Entries iterate in slot order. */
static const char runtime_slab[] =
	"static uint32_t gxr_slabs; /* slabs made, all threads: each starts its generations elsewhere */\n"
	"static struct gxr_map *gxr_slab_new(int line)\n"
	"{\n"
	"\tstruct gxr_map *m = gxr_map_new(line);\n"
	"\tuint32_t n, g;\n"
	"#if GXR_THREADS\n"
	"\tn = __atomic_add_fetch(&gxr_slabs, 1, __ATOMIC_RELAXED);\n"
	"#else\n"
	"\tn = ++gxr_slabs;\n"
	"#endif\n"
	"\tg = n * 2654435761u; /* scrambled (Knuth's multiplicative hash) */\n"
	"\tm->base = g ? g : 1;\n"
	"\treturn m;\n"
	"}\n"
	"/* room for more slots: the arrays grow in place (entries keep their slots) */\n"
	"static void gxr_slab_grow(const struct gxr_mapkind *t, struct gxr_map *m, int line)\n"
	"{\n"
	"\tsize_t cap = m->cap ? m->cap * 2 : 8;\n"
	"\tif (cap > UINT32_MAX)\n"
	"\t\tcap = UINT32_MAX;\n"
	"\tif (m->n == cap)\n"
	"\t\tgxr_panic(line, \"slab too large\");\n"
	"\tm->keys = gxr_xgrow(m->keys, cap, sizeof(uint64_t), line);\n"
	"\tm->vals = gxr_xgrow(m->vals, cap, t->vsize, line);\n"
	"\tm->dead = gxr_xgrow(m->dead, cap, sizeof *m->dead, line);\n"
	"\tif (t->ownv)\n"
	"\t\tm->vown = gxr_xgrow(m->vown, cap, sizeof *m->vown, line);\n"
	"\tm->cap = cap;\n"
	"\tgxr_map_tables(m, cap * (sizeof(uint64_t) + t->vsize + sizeof *m->dead + (t->ownv ? sizeof *m->vown : 0)) +\n"
	"\t                       m->fcap * sizeof *m->freel, line);\n"
	"}\n"
	"static uint64_t gxr_slab_add(const struct gxr_mapkind *t, struct gxr_map *m, void *v, int line)\n"
	"{\n"
	"\tsize_t x;\n"
	"\tuint64_t *keys;\n"
	"\tif (m->nfree) {\n"
	"\t\tx = m->freel[--m->nfree]; /* keys[x]: the next handle already */\n"
	"\t} else {\n"
	"\t\tif (m->n == m->cap)\n"
	"\t\t\tgxr_slab_grow(t, m, line);\n"
	"\t\tx = m->n++;\n"
	"\t\t((uint64_t *)m->keys)[x] = (uint64_t)x << 32 | m->base;\n"
	"\t}\n"
	"\tkeys = m->keys;\n"
	"\tif (t->ownv)\n"
	"\t\tm->vown[x] = gxr_map_own(m, t->ownv, t->sizev, v, line);\n"
	"\tmemcpy((char *)m->vals + x * t->vsize, v, t->vsize);\n"
	"\tm->dead[x] = false;\n"
	"\tm->live++;\n"
	"\treturn keys[x];\n"
	"}\n"
	"static bool gxr_slab_remove(struct gxr_map *m, uint64_t h, int line)\n"
	"{\n"
	"\tsize_t x = gxr_slab_find(m, h);\n"
	"\tuint32_t g, retired = m->base == 1 ? UINT32_MAX : m->base - 1;\n"
	"\tif (!x)\n"
	"\t\treturn false;\n"
	"\tx--;\n"
	"\tm->dead[x] = true;\n"
	"\tm->live--;\n"
	"\tif (m->vown) {\n"
	"\t\tgxr_map_drop(m, m->vown[x]);\n"
	"\t\tm->vown[x] = NULL;\n"
	"\t}\n"
	"\tg = (uint32_t)h + 1;\n"
	"\tif (!g)\n"
	"\t\tg = 1;\n"
	"\t((uint64_t *)m->keys)[x] = (uint64_t)x << 32 | g; /* matches no handle given out */\n"
	"\tif (g == retired) /* every other generation used: the slot retires */\n"
	"\t\treturn true;\n"
	"\tif (m->nfree == m->fcap) {\n"
	"\t\tsize_t was = m->fcap;\n"
	"\t\tm->fcap = m->fcap ? m->fcap * 2 : 8;\n"
	"\t\tm->freel = gxr_xgrow(m->freel, m->fcap, sizeof *m->freel, line);\n"
	"\t\tgxr_map_tables(m, m->tbytes + (m->fcap - was) * sizeof *m->freel, line);\n"
	"\t}\n"
	"\tm->freel[m->nfree++] = (uint32_t)x;\n"
	"\treturn true;\n"
	"}\n";
static const char runtime_slab_copy[] =
	"/* a copy of slab v (returned out of a pool): the same slots and generations,\n"
	" * so its handles name the copy's entries; values copied with copy (or as they are) */\n"
	"static struct gxr_map *gxr_slab_copy(const struct gxr_mapkind *t, const struct gxr_map *v,\n"
	"                                     void (*copy)(void *, int), int line)\n"
	"{\n"
	"\tstruct gxr_map *m = gxr_map_new(line);\n"
	"\tsize_t i;\n"
	"\tm->base = v->base;\n"
	"\twhile (m->cap < v->n)\n"
	"\t\tgxr_slab_grow(t, m, line);\n"
	"\tm->n = v->n;\n"
	"\tm->live = v->live;\n"
	"\tif (v->n) {\n"
	"\t\tmemcpy(m->keys, v->keys, v->n * sizeof(uint64_t));\n"
	"\t\tmemcpy(m->dead, v->dead, v->n * sizeof *m->dead);\n"
	"\t\tmemcpy(m->vals, v->vals, v->n * t->vsize);\n"
	"\t}\n"
	"\tif (v->nfree) {\n"
	"\t\tm->freel = gxr_xgrow(NULL, v->nfree, sizeof *m->freel, line);\n"
	"\t\tmemcpy(m->freel, v->freel, v->nfree * sizeof *m->freel);\n"
	"\t\tm->nfree = m->fcap = v->nfree;\n"
	"\t\tgxr_map_tables(m, m->tbytes + m->fcap * sizeof *m->freel, line);\n"
	"\t}\n"
	"\tfor (i = 0; i < v->n; i++) {\n"
	"\t\tif (t->ownv)\n"
	"\t\t\tm->vown[i] = NULL;\n"
	"\t\tif (v->dead[i])\n"
	"\t\t\tcontinue;\n"
	"\t\tif (copy)\n"
	"\t\t\tcopy((char *)m->vals + i * t->vsize, line);\n"
	"\t\tif (t->ownv)\n"
	"\t\t\tm->vown[i] = gxr_map_own(m, t->ownv, t->sizev, (char *)m->vals + i * t->vsize, line);\n"
	"\t}\n"
	"\treturn m;\n"
	"}\n";
static const char runtime_map_find[] =
	"/* entry + 1 of a live key, or 0 */\n"
	"static inline size_t gxr_map_find(const struct gxr_mapkind *t, const struct gxr_map *m, const void *k)\n"
	"{\n"
	"\tint found = 0;\n"
	"\tsize_t s, w;\n"
	"\tif (!t->hash)\n"
	"\t\treturn gxr_slab_find(m, *(const uint64_t *)k);\n"
	"\tif (!m->slots)\n"
	"\t\treturn 0;\n"
	"\ts = gxr_map_slot(t, m, k, &found, &w, NULL);\n"
	"\treturn found ? m->index[s] & GXR_IMASK : 0;\n"
	"}\n"
	"static inline void *gxr_map_at(const struct gxr_mapkind *t, const struct gxr_map *m, const void *k, int line)\n"
	"{\n"
	"\tsize_t x = gxr_map_find(t, m, k);\n"
	"\tif (!x)\n"
	"\t\tgxr_panic(line, t->hash ? \"map key not found\" : \"stale or foreign id\");\n"
	"\treturn (char *)m->vals + (x - 1) * t->vsize;\n"
	"}\n"
	"static bool gxr_map_delete(const struct gxr_mapkind *t, struct gxr_map *m, const void *k)\n"
	"{\n"
	"\tint found = 0;\n"
	"\tsize_t s, x, w;\n"
	"\tif (!m->slots)\n"
	"\t\treturn false;\n"
	"\ts = gxr_map_slot(t, m, k, &found, &w, NULL);\n"
	"\tif (!found)\n"
	"\t\treturn false;\n"
	"\tx = (m->index[s] & GXR_IMASK) - 1;\n"
	"\tm->index[s] = GXR_TOMB;\n"
	"\tm->dead[x] = true;\n"
	"\tm->live--;\n"
	"\tif (m->kown) {\n"
	"\t\tgxr_map_drop(m, m->kown[x]);\n"
	"\t\tm->kown[x] = NULL;\n"
	"\t}\n"
	"\tif (m->vown) {\n"
	"\t\tgxr_map_drop(m, m->vown[x]);\n"
	"\t\tm->vown[x] = NULL;\n"
	"\t}\n"
	"\treturn true;\n"
	"}\n";

/* tasks: for programs that use group, spawn, yield, sleep, wait_read or wait_write
 * (src/runtime/tasks.c, as strings: tools/embed.sh) */
#include "rt_tasks.h"
/* decimal: for programs that use it (src/runtime/decimal.c) */
#include "rt_decimal.h"
/* parallel: for programs that use it (src/runtime/threads.c) */
#include "rt_threads.h"
/* blocks: for programs that call such a function (src/runtime/blocking.c) */
#include "rt_blocking.h"

/* panic(msg) from a G program. */
static const char runtime_user[] =
	"static inline _Noreturn void gxr_upanic(gxr_str msg, int line)\n"
	"{\n"
	"\tgxr_panic_claim();\n"
	"\tfprintf(stderr, \"%s:%d: panic: %.*s\\n\", gxr_files[(unsigned)line >> GXR_LINE_SHIFT],\n"
	"\t        line & ((1 << GXR_LINE_SHIFT) - 1), (int)msg.len, msg.ptr);\n"
	"\tgxr_panic_where();\n"
	"\tif (getenv(\"GX_ABORT\"))\n"
	"\t\tabort();\n"
	"\texit(2);\n"
	"}\n"
	"/* assert(cond, msg) and assert_eq(got, want), failing */\n"
	"static inline _Noreturn void gxr_assert_fail(gxr_str msg, int line)\n"
	"{\n"
	"\tgxr_panic_claim();\n"
	"\tfprintf(stderr, \"%s:%d: panic: assertion failed%s%.*s\\n\", gxr_files[(unsigned)line >> GXR_LINE_SHIFT],\n"
	"\t        line & ((1 << GXR_LINE_SHIFT) - 1), msg.len ? \": \" : \"\", (int)msg.len, msg.ptr);\n"
	"\tgxr_panic_where();\n"
	"\tif (getenv(\"GX_ABORT\"))\n"
	"\t\tabort();\n"
	"\texit(2);\n"
	"}\n"
	"static inline _Noreturn void gxr_assert_eq_fail(gxr_str got, gxr_str want, int quote, int line)\n"
	"{\n"
	"\tgxr_panic_claim();\n"
	"\tconst char *q = quote ? \"\\\"\" : \"\";\n"
	"\tfprintf(stderr, \"%s:%d: panic: assert_eq: got %s%.*s%s, want %s%.*s%s\\n\",\n"
	"\t        gxr_files[(unsigned)line >> GXR_LINE_SHIFT], line & ((1 << GXR_LINE_SHIFT) - 1),\n"
	"\t        q, (int)got.len, got.ptr, q, q, (int)want.len, want.ptr, q);\n"
	"\tgxr_panic_where();\n"
	"\tif (getenv(\"GX_ABORT\"))\n"
	"\t\tabort();\n"
	"\texit(2);\n"
	"}\n";

static void emit_runtime(struct emitter *e)
{
	FILE *o = e->o;
	size_t i;
	int k;

	fputs(runtime_head, o);
	/* runtime line arguments carry the file like node lines: line | index << shift */
	fprintf(o, "#define GXR_LINE_SHIFT %d\n"
	           "#define GXR_AT(file, line) (((file) << GXR_LINE_SHIFT) | (line)) /* a panic's location */\n"
	           "static const char *const gxr_files[] = {", LINE_SHIFT);
	for (k = 0; k < src_count(); k++) {
		fputc(' ', o);
		put_cbytes(o, (const unsigned char *)src_path(k), strlen(src_path(k)));
		fputc(',', o);
	}
	fputs(" };\n", o);
	fputs("static int gxr_argc; /* main's, for lib/os's args() */\nstatic char **gxr_argv;\n", o);
	fputs(runtime_panic, o);
	fputs(runtime_str, o);
	fputs(runtime_chunkcache, o);
	fputs(runtime_seed, o);
	fputs(runtime_seed2, o);
	if (emit_prov)
		fputs(runtime_chunk_grow, o);
	fputs(runtime_seed3, o);
	fputs(runtime_stats, o);
	fputs(runtime_alloc, o);
	fputs(runtime_stdout, o);
	fputs(runtime_place, o);
	fputs(runtime_pool, o);
	if (emit_prov) {
		fputs(runtime_prov0, o);
		fputs(runtime_prov, o);
		fputs(runtime_prov2, o);
		fputs(runtime_prov3, o);
	}
	fputs(runtime_fmt, o);
	fputs(runtime_spec, o);
	fputs(runtime_user, o);
	if (type_map_first()) {
		fputs("#if !GXR_MAPHASH_SIP\n", o);
		fputs(runtime_maphash_fast, o);
		fputs("#endif\n", o);
		fputs(runtime_map, o);
		fputs(runtime_map_hash, o);
		fputs(runtime_map_borrow, o);
		fputs(runtime_map_borrow2, o);
		fputs(runtime_slab_find, o);
		fputs(runtime_map_ops, o);
		fputs(runtime_map_grow, o);
		fputs(runtime_map_harden, o);
		fputs(runtime_map_put, o);
		fputs(runtime_map_find, o);
		fputs(runtime_slab, o);
		fputs(runtime_slab_copy, o);
	}
	if (check_uses_tasks())
		for (i = 0; i < sizeof runtime_task / sizeof runtime_task[0]; i++)
			fputs(runtime_task[i], o);
	if (check_uses_blocking())
		for (i = 0; i < sizeof runtime_blocking / sizeof runtime_blocking[0]; i++)
			fputs(runtime_blocking[i], o);
	fputs(runtime_fault, o);
	if (check_uses_decimal())
		for (i = 0; i < sizeof runtime_decimal / sizeof runtime_decimal[0]; i++)
			fputs(runtime_decimal[i], o);
	if (check_uses_threads())
		for (i = 0; i < sizeof runtime_threads / sizeof runtime_threads[0]; i++)
			fputs(runtime_threads[i], o);
	fputs("static inline int64_t gxr_cv_s(int64_t v, int bits, int sgn, int line)\n{\n"
	      "\tif (sgn ? (bits < 64 && (v < -(INT64_C(1) << (bits - 1)) || v >= INT64_C(1) << (bits - 1)))\n"
	      "\t        : (v < 0 || (bits < 64 && (uint64_t)v >> bits)))\n"
	      "\t\tgxr_panic(line, \"integer conversion out of range\");\n\treturn v;\n}\n"
	      "static inline uint64_t gxr_cv_u(uint64_t v, int bits, int sgn, int line)\n{\n"
	      "\tif (sgn ? v >> (bits - 1) : bits < 64 && v >> bits)\n"
	      "\t\tgxr_panic(line, \"integer conversion out of range\");\n\treturn v;\n}\n", o);
	for (i = 0; i < sizeof ints / sizeof ints[0]; i++) {
		const char *T = ints[i].t->cname, *S = sfx(ints[i].t), *W = wide(ints[i].t);

		for (k = 0; k < 3; k++) {
			const char *name = k == 0 ? "add" : k == 1 ? "sub" : "mul";
			const char *ovf;

			/* tcc has no __builtin_*_overflow: the checks by hand, in 64 bits */
			if (ints[i].min)
				ovf = k == 0 ? "b > 0 ? A > MX - B : A < MN - B"
				    : k == 1 ? "b < 0 ? A > MX + B : A < MN + B"
				    : "A && B && (A > 0 ? (B > 0 ? A > MX / B : B < MN / A) : (B > 0 ? A < MN / B : B < MX / A))";
			else
				ovf = k == 0 ? "A + B < A || A + B > MX"
				    : k == 1 ? "B > A"
				    : "A && (A * B / A != B || A * B > MX)";
			fprintf(o, "static inline %s gxr_ovf_%s_%s(%s a, %s b, int line)\n{\n"
			           "#if defined __GNUC__ && !defined __TINYC__\n"
			           "\t%s r;\n\tif (__builtin_%s_overflow(a, b, &r))\n"
			           "\t\tgxr_panic(line, \"integer overflow\");\n\treturn r;\n"
			           "#else\n", T, name, S, T, T, T, name);
			if (ints[i].min)
				fprintf(o, "\tconst int64_t A = a, B = b, MN = %s, MX = -(MN + 1);\n", ints[i].min);
			else
				fprintf(o, "\tconst uint64_t A = a, B = b, MX = (%s)-1;\n", T);
			fprintf(o, "\tif (%s)\n\t\tgxr_panic(line, \"integer overflow\");\n"
			           "\treturn (%s)(A %s B);\n#endif\n}\n",
			        ovf, T, k == 0 ? "+" : k == 1 ? "-" : "*");
		}
		for (k = 0; k < 2; k++) {
			const char *name = k ? "mod" : "div", *op = k ? "%" : "/";

			fprintf(o, "static inline %s gxr_%s_%s(%s a, %s b, int line)\n{\n", T, name, S, T, T);
			fputs("\tif (b == 0)\n\t\tgxr_panic(line, \"integer division by zero\");\n", o);
			if (ints[i].min)
				fprintf(o, "\tif (b == -1 && a == %s)\n"
				           "\t\tgxr_panic(line, \"integer division overflow\");\n", ints[i].min);
			fprintf(o, "\treturn (%s)(a %s b);\n}\n", T, op);
		}
		for (k = 0; k < 4; k++) {
			int left = k < 2, sgn = k % 2 == 0;

			fprintf(o, "static inline %s gxr_%s_%s_%c(%s a, %s n, int line)\n{\n",
			        T, left ? "shl" : "shr", S, sgn ? 'i' : 'u', T, sgn ? "int64_t" : "uint64_t");
			if (sgn)
				fputs("\tif (n < 0)\n\t\tgxr_panic(line, \"negative shift count\");\n", o);
			fprintf(o, "\tif ((uint64_t)n >= sizeof(%s) * 8u)\n"
			           "\t\tgxr_panic(line, \"shift count too large\");\n", T);
			if (left)
				fprintf(o, "\treturn (%s)((%s)a << n);\n}\n", T, W);
			else
				fprintf(o, "\treturn (%s)(a >> n);\n}\n", T);
		}
		fprintf(o, "static inline %s gxr_f2i_%s(double x, int line)\n{\n"
		           "\tif (!(x > %s && x < %s))\n"
		           "\t\tgxr_panic(line, \"float to integer conversion out of range\");\n"
		           "\treturn (%s)x;\n}\n", T, S, ints[i].lo, ints[i].hi, T);
	}
	/* float subtraction through a function: gcc 14 folds 0.0 - B to -B for
	 * any B it can negate ((double)n, c ? 9.5 : 0.0), -0 for B = +0, even at
	 * -O0 (difffuzz, nightlies 2026-11-02 and 2026-11-03); through a call it
	 * can't */
	fputs("static inline double gxr_fsub_f64(double a, double b)\n{\n\treturn a - b;\n}\n"
	      "static inline float gxr_fsub_f32(float a, float b)\n{\n\treturn a - b;\n}\n", o);
}

/* ---- expressions (always fully parenthesized) ---- */

static unsigned hexval(char ch)
{
	return ch <= '9' ? (unsigned)(ch - '0') : (unsigned)((ch | 0x20) - 'a' + 10);
}

/* Decodes a lexer-validated G string literal into raw bytes. */
static size_t decode_str(const char *t, unsigned char *out)
{
	const char *p = t + 1;
	size_t n = 0;

	while (*p != '"') {
		if (*p != '\\') {
			out[n++] = (unsigned char)*p++;
			continue;
		}
		p++;
		switch (*p) {
		case 'n': out[n++] = '\n'; p++; break;
		case 't': out[n++] = '\t'; p++; break;
		case 'r': out[n++] = '\r'; p++; break;
		case '0': out[n++] = 0; p++; break;
		case 'x': out[n++] = (unsigned char)(hexval(p[1]) * 16 + hexval(p[2])); p += 3; break;
		default:  out[n++] = (unsigned char)*p++; break; /* \\ \" \' \$ */
		}
	}
	return n;
}

/* string-typed literal -> gxr_str compound literal; &C.char-typed -> plain C literal */
static void emit_str(struct emitter *e, const struct node *n)
{
	unsigned char *buf = arena_alloc(e->a, strlen(n->raw.text));
	size_t len = decode_str(n->raw.text, buf);

	if (n->ty == &ty_string) {
		fputs("(gxr_str){ ", e->o);
		put_cbytes(e->o, buf, len);
		fprintf(e->o, ", %lu }", (unsigned long)len);
	} else {
		put_cbytes(e->o, buf, len);
	}
}

static void emit_fn_name(struct emitter *e, const struct node *fn);

/* "(" when an expression of precedence p needs parentheses in context ctx */
static int open_prec(struct emitter *e, int p, int ctx)
{
	if (p >= ctx)
		return 0;
	fputc('(', e->o);
	return 1;
}

static void close_prec(struct emitter *e, int paren)
{
	if (paren)
		fputc(')', e->o);
}

/* Literal value v (negated if neg) as type t, as it would be written in C: a
 * plain int literal when the value fits int (C converts it where it is used);
 * otherwise spelled with t's exact C type, without signed overflow. hex: the
 * source wrote it in hex (text: as written, when it fits). */
static void emit_int_value(struct emitter *e, const struct type *t, uint64_t v, int neg, const char *hex,
                           int ctx)
{
	FILE *o = e->o;
	int paren;

	if (neg && v == 0)
		neg = 0;
	paren = neg || (t == &ty_usize && v > INT32_MAX) || (t->kind == TY_FLOAT && v > UINT64_C(1) << 53) ?
	        open_prec(e, P_UNARY, ctx) : 0;
	if (neg && !(v == (uint64_t)INT64_MAX + 1 || (v == (uint64_t)INT32_MAX + 1 && t->bits == 32)))
		fputc('-', o); /* INT32_MIN, INT64_MIN carry their sign */
	if (t->kind == TY_FLOAT) {
		if (v <= UINT64_C(1) << 53)
			fprintf(o, "%llu.0%s", (unsigned long long)v, t->bits == 32 ? "f" : "");
		else
			fprintf(o, "(%s)UINT64_C(%llu)", t->cname, (unsigned long long)v);
	} else if (v <= INT32_MAX) {
		if (hex)
			fputs(hex, o);
		else
			fprintf(o, "%llu", (unsigned long long)v);
	} else if (neg) { /* signed, below INT32_MIN or equal to it */
		if (v == (uint64_t)INT32_MAX + 1 && t->bits == 32)
			fputs("INT32_MIN", o);
		else if (v == (uint64_t)INT64_MAX + 1)
			fputs("INT64_MIN", o);
		else
			fprintf(o, "INT64_C(%llu)", (unsigned long long)v);
	} else {
		if (t == &ty_usize)
			fputs("(size_t)", o);
		if (t->is_signed)
			fputs("INT64_C(", o);
		else if (t->bits == 64)
			fputs("UINT64_C(", o);
		if (hex)
			fputs(hex, o);
		else
			fprintf(o, "%llu", (unsigned long long)v);
		fputs(t->is_signed || t->bits == 64 ? ")" : "u", o);
	}
	close_prec(e, paren);
}

/* A char literal's value v as C writes it: 'c' for printable ASCII and the
 * usual escapes (an int in C, with the same value), else the number. */
static void emit_char_value(struct emitter *e, const struct type *t, uint64_t v, int ctx)
{
	char hex[8];

	if (t->kind == TY_FLOAT) {
		emit_int_value(e, t, v, 0, NULL, ctx);
		return;
	}
	switch (v) {
	case '\n': fputs("'\\n'", e->o); return;
	case '\t': fputs("'\\t'", e->o); return;
	case '\r': fputs("'\\r'", e->o); return;
	case 0:    fputs("'\\0'", e->o); return;
	case '\\': fputs("'\\\\'", e->o); return;
	case '\'': fputs("'\\''", e->o); return;
	default:
		break;
	}
	if (v >= 0x20 && v < 0x7f) {
		fprintf(e->o, "'%c'", (int)v);
		return;
	}
	snprintf(hex, sizeof hex, "0x%02X", (unsigned)v);
	emit_int_value(e, t, v, 0, hex, ctx);
}

static const char *ctype(struct emitter *e, const struct type *t);
static const char *fn_cname(struct emitter *e, const struct node *fn);
/* a constant table's C name: its slice; the data is name_d, a row k of it name_k */
static const char *table_name(struct emitter *e, const struct node *decl)
{
	return strfmt(e, "gxd_%d_%s", decl->line >> LINE_SHIFT, decl->cst.name);
}

static void emit_name(struct emitter *e, const struct node *n)
{
	if (n->sym && n->sym->kind == SYM_FN) /* a function as a value: its thunk, no context */
		fprintf(e->o, "((%s){ gxf_%s, NULL })", n->ty->cname, fn_cname(e, n->sym->decl));
	else if (n->sym && n->sym->kind == SYM_TABLE)
		fputs(table_name(e, n->sym->decl), e->o);
	else if (!n->sym) /* temporary or other emitter-made reference */
		fputs(n->ident.name, e->o);
	else
		fprintf(e->o, "v_%s", n->ident.name);
}

/* A table's rows (nested literals) first, then its elements: each array on
 * one line, as the reachability pass reads data. Elements are C constant
 * expressions: literals, casts of them, { "bytes", n } for strings, and
 * { (T *)row_d, n, n, NULL } for rows. */
static int table_len(const struct node *lit)
{
	const struct node *x;
	int k = 0;

	for (x = lit->alit.elems; x; x = x->next)
		k++;
	return k;
}

/* the C initializer of a table value x named name: a row is { (T *)name_d, n, n, NULL },
 * a struct { .f_a = ..., }, an enum variant { .tag = k }, a string { "bytes", n } */
static void table_init(struct emitter *e, const struct node *x, const char *name)
{
	FILE *o = e->o;
	const struct node *f;

	if (x->kind == N_ALIT && table_len(x)) {
		fprintf(o, "{ (%s *)%s_d, %d, %d, NULL }", ctype(e, x->ty->elem), name, table_len(x), table_len(x));
	} else if (x->kind == N_ALIT) {
		fputs("{ NULL, 0, 0, NULL }", o);
	} else if (x->kind == N_SLIT) {
		fputs("{ ", o);
		for (f = x->slit.inits; f; f = f->next) {
			fprintf(o, "%s.f_%s = ", f == x->slit.inits ? "" : ", ", f->finit.name);
			table_init(e, f->finit.value, name); /* (a field can't be a slice: no row) */
		}
		fputs(" }", o);
	} else if (x->kind == N_FIELD && x->field.base->sym && x->field.base->sym->kind == SYM_TYPE) {
		fprintf(o, "{ .tag = %s }", tag_at(e, x->ty, x->aux));
	} else if (x->kind == N_STR) {
		unsigned char *buf = arena_alloc(e->a, strlen(x->raw.text) + 1);
		size_t len = decode_str(x->raw.text, buf);

		fputs("{ ", o);
		put_cbytes(o, buf, len);
		fprintf(o, ", %lu }", (unsigned long)len);
	} else {
		emit_arg(e, x);
	}
}

/* the rows inside x (nested tables) first, then x's own array */
static void table_rows(struct emitter *e, const struct node *x, const char *name)
{
	const struct node *y;
	int k;

	if (x->kind != N_ALIT)
		return;
	for (y = x->alit.elems, k = 0; y; y = y->next, k++)
		table_rows(e, y, strfmt(e, "%s_%d", name, k));
	if (!table_len(x))
		return;
	fprintf(e->o, "static %s const %s_d[] = { ", ctype(e, x->ty->elem), name);
	for (y = x->alit.elems, k = 0; y; y = y->next, k++) {
		if (k)
			fputs(", ", e->o);
		table_init(e, y, strfmt(e, "%s_%d", name, k));
	}
	fputs(" };\n", e->o);
}

static void emit_table(struct emitter *e, const struct node *decl)
{
	const char *name = table_name(e, decl);
	const struct node *lit = decl->cst.value;
	int k = table_len(lit);

	table_rows(e, lit, name);
	if (k)
		fprintf(e->o, "static %s const %s = { (%s *)%s_d, %d, %d, NULL };\n", decl->ty->cname, name,
		        ctype(e, lit->ty->elem), name, k, k);
	else
		fprintf(e->o, "static %s const %s = { NULL, 0, 0, NULL };\n", decl->ty->cname, name);
}

/* A hex or octal literal as C writes it (0o755: 0755), or NULL */
static const char *hex_text(struct emitter *e, const char *lit)
{
	if (lit[0] == '0' && (lit[1] == 'o' || lit[1] == 'O'))
		return strfmt(e, "0%s", lit + 2);
	return lit[0] == '0' && (lit[1] == 'x' || lit[1] == 'X') ? lit : NULL;
}

/* A shift by a literal count the type can take: no check needed. */
static int const_shift(const struct node *r, const struct type *t)
{
	uint64_t v;

	return r->kind == N_INT && int_lit_value(r->raw.text, &v) && v < (uint64_t)t->bits;
}

/* a number literal as a decimal: its exact value, computed now */
static void emit_dec_lit(struct emitter *e, const struct node *n, int neg)
{
	uint32_t c[3];
	int scale;

	if (!dec_lit_value(n->raw.text, c, &scale))
		die("emit: decimal literal %s at %d:%d", n->raw.text, n->line, n->col);
	neg = neg && (c[0] || c[1] || c[2]);
	fprintf(e->o, "(gxr_dec){ { %luu, %luu, %luu }, %d, %d }", (unsigned long)c[0], (unsigned long)c[1],
	        (unsigned long)c[2], scale, neg);
}

/* T(x) to or from decimal */
static void emit_dec_conv(struct emitter *e, const struct node *n, const struct type *to, const struct type *from)
{
	FILE *o = e->o;
	const struct node *x = n->call.args;
	char max[32];

	if (to == &ty_decimal) {
		if (from->kind == TY_FLOAT) {
			fputs("gxr_dec_from_f64(", o);
			emit_arg(e, x);
			fprintf(o, ", %s)", at(e, n->line));
		} else if (from->is_signed) {
			fputs("gxr_dec_from_i64(", o);
			emit_arg(e, x);
			fputc(')', o);
		} else {
			fputs("gxr_dec_from_u64(", o);
			emit_arg(e, x);
			fputs(", 0)", o);
		}
		return;
	}
	if (to->kind == TY_FLOAT) {
		fprintf(o, "(%s)gxr_dec_to_f64(", to->cname);
		emit_arg(e, x);
		fputc(')', o);
		return;
	}
	/* integers: the integer part, which must fit (INT32_MAX, UINT8_MAX, SIZE_MAX) */
	if (to == &ty_usize)
		snprintf(max, sizeof max, "SIZE");
	else
		snprintf(max, sizeof max, "%sINT%d", to->is_signed ? "" : "U", to->bits);
	fprintf(o, "(%s)gxr_dec_to_%s(", to->cname, to->is_signed ? "int" : "u64");
	emit_arg(e, x);
	if (to->is_signed)
		fprintf(o, ", %s_MIN, %s_MAX, %s)", max, max, at(e, n->line));
	else
		fprintf(o, ", %s_MAX, %s)", max, at(e, n->line));
}

static void emit_unary(struct emitter *e, const struct node *n, int ctx)
{
	FILE *o = e->o;
	const struct node *x = n->unary.operand;
	const struct type *t = n->ty;
	uint64_t v;
	int paren;

	if (n->unary.op == T_MINUS && t == &ty_decimal) {
		if (x->kind == N_INT || x->kind == N_FLOAT)
			emit_dec_lit(e, x, 1);
		else {
			fputs("gxr_dec_neg(", o);
			emit_arg(e, x);
			fputc(')', o);
		}
		return;
	}
	if (n->unary.op == T_MINUS && x->kind == N_INT) {
		int_lit_value(x->raw.text, &v);
		emit_int_value(e, t, v, 1, NULL, ctx);
		return;
	}
	if (n->unary.op == T_AMP && x->kind == N_UNARY && x->unary.op == T_STAR) { /* &*p is p */
		emit_in(e, x->unary.operand, ctx);
		return;
	}
	paren = open_prec(e, P_UNARY, ctx);
	switch (n->unary.op) {
	case T_MINUS:
		if (t->kind == TY_INT) { /* checked: -MIN overflows (and -x of an unsigned x but 0, in a generic) */
			fprintf(o, "gxr_ovf_sub_%s(0, ", sfx(t));
			emit_arg(e, x);
			fprintf(o, ", %s)", at(e, n->line));
		} else {
			fputc('-', o);
			emit_operand(e, x, t, P_POSTFIX); /* postfix: never "- -x", which C reads as "--x" */
		}
		break;
	case T_SUBW:
		if (!wraps(t)) { /* wrapping: negate as unsigned */
			fprintf(o, "(%s)-(%s)", t->cname, wide(t));
			emit_in(e, x, P_UNARY);
		} else {
			fputc('-', o);
			emit_operand(e, x, t, P_POSTFIX); /* postfix: never "- -x", which C reads as "--x" */
		}
		break;
	case T_TILDE:
		if (wraps(t))
			fputc('~', o);
		else
			fprintf(o, "(%s)~(%s)", t->cname, wide(t));
		emit_operand(e, x, t, P_UNARY);
		break;
	case T_AMP:
		if (x->kind == N_SLIT || (x->kind == N_FIELD && !x->field.base->ty)) {
			/* &S{...}, &E.V: a copy of the value in the current arena */
			fprintf(o, "(%s*)gxr_dup(&", x->ty->cname);
			emit_expr(e, x);
			fprintf(o, ", sizeof(%s), %s)", x->ty->cname, at(e, n->line));
			break;
		}
		if (n->ty && n->ty->kind == TY_PTR && n->ty->ro) { /* &x of an immutable x: C's const dropped */
			fputc('(', o);
			emit_type(e, n->ty);
			fputc(')', o);
		}
		fputc('&', o);
		emit_expr(e, x);
		break;
	case T_NOT:
	case T_STAR:
		fputs(tok_text(n->unary.op), o);
		emit_in(e, x, P_UNARY);
		break;
	default:
		die("emit: bad unary operator at %d:%d", n->line, n->col);
	}
	close_prec(e, paren);
}

/* Might C type x as int where the language types it t? Integer literals are
 * written plain (C converts them where they are used), which is right
 * except where the operand's own type decides the operation: unsigned
 * arithmetic, bitwise operators and shifts, unary - and ~. */
static int int_typed(const struct node *x, const struct type *t)
{
	if (t == &ty_i32 || t->kind != TY_INT)
		return 0;
	switch (x->kind) {
	case N_INT:
	case N_CHAR:
		return 1;
	case N_UNARY:
		return x->unary.op == T_MINUS && x->unary.operand->kind == N_INT;
	case N_COND:
		return int_typed(x->if_.then, t) || int_typed(x->if_.els, t);
	case N_CALL: /* T(x) of a T is x */
		return x->call.callee->sym && x->call.callee->sym->kind == SYM_TYPE && x->call.args->ty == t &&
		       int_typed(x->call.args, t);
	default:
		return 0;
	}
}

/* an operand whose type decides the operation: cast when C would see an int */
static void emit_operand(struct emitter *e, const struct node *x, const struct type *t, int ctx)
{
	int paren;

	if (!int_typed(x, t)) {
		emit_in(e, x, ctx);
		return;
	}
	paren = open_prec(e, P_UNARY, ctx);
	fprintf(e->o, "(%s)", t->cname);
	emit_in(e, x, P_UNARY);
	close_prec(e, paren);
}

static int op_prec(enum tok_kind op)
{
	switch (op) {
	case T_STAR: case T_MULW: case T_SLASH: case T_PERCENT: return P_MUL;
	case T_PLUS: case T_MINUS: case T_ADDW: case T_SUBW: return P_ADD;
	case T_SHL: case T_SHR: return P_SHIFT;
	case T_LT: case T_LE: case T_GT: case T_GE: return P_REL;
	case T_EQ: case T_NE: return P_EQ;
	case T_AMP: return P_BAND;
	case T_CARET: return P_BXOR;
	case T_PIPE: return P_BOR;
	case T_ANDAND: return P_LAND;
	default: return P_LOR;
	}
}

static int is_op(const struct node *n, enum tok_kind op)
{
	return n->kind == N_BINARY && n->bin.op == op;
}

/* What an operand of op on the given side accepts bare. Beyond C's rules,
 * operands that gcc and clang ask to parenthesize (-Wparentheses) are:
 * anything but a unary in shifts and bitwise operators, comparisons in
 * comparisons, !x compared, && inside ||. */
static int operand_ctx(enum tok_kind op, const struct node *x, int right)
{
	int p = op_prec(op);

	switch (p) {
	case P_MUL:
	case P_ADD:
		return right ? p + 1 : p;
	case P_SHIFT:
	case P_BAND:
	case P_BXOR:
	case P_BOR:
		return P_UNARY;
	case P_REL:
	case P_EQ:
		return x->kind == N_UNARY && x->unary.op == T_NOT ? P_POSTFIX : P_SHIFT;
	default: /* && || */
		return !right && is_op(x, op) ? p : P_BOR;
	}
}

static void emit_binary(struct emitter *e, enum tok_kind op, const struct node *l,
                        const struct node *r, int line, int ctx)
{
	FILE *o = e->o;
	const struct type *ot = l->ty; /* operand type */
	int paren;

	if (ot->kind == TY_OPTION && !is_bareopt(ot)) { /* x == none, x != none */
		paren = op == T_EQ ? open_prec(e, P_UNARY, ctx) : 0;
		fputs(op == T_EQ ? "!" : "", o);
		emit_expr(e, l->kind == N_NONE ? r : l);
		fputs(".ok", o);
		close_prec(e, paren);
		return;
	}
	if (ot->kind == TY_STRUCT || ot->kind == TY_ENUM || ot->kind == TY_FN ||
	    (ot == &ty_string && (op == T_EQ || op == T_NE))) {
		paren = op == T_NE ? open_prec(e, P_UNARY, ctx) : 0;
		if (ot == &ty_string)
			fputs(op == T_NE ? "!gxr_str_eq(" : "gxr_str_eq(", o);
		else
			fprintf(o, "%sgxr_eq_%s(", op == T_NE ? "!" : "", ot->cname);
		emit_arg(e, l);
		fputs(", ", o);
		emit_arg(e, r);
		fputc(')', o);
		close_prec(e, paren);
		return;
	}
	if (ot == &ty_decimal) { /* the runtime's arithmetic; comparisons through gxr_dec_cmp */
		const char *f = op == T_PLUS ? "add" : op == T_MINUS ? "sub" : op == T_STAR ? "mul" : op == T_SLASH ? "div" : NULL;

		paren = f ? 0 : open_prec(e, op_prec(op), ctx);
		fprintf(o, "gxr_dec_%s(", f ? f : "cmp");
		emit_arg(e, l);
		fputs(", ", o);
		emit_arg(e, r);
		if (f)
			fprintf(o, ", %s)", at(e, line));
		else
			fprintf(o, ") %s 0", tok_text(op));
		close_prec(e, paren);
		return;
	}
	if (ot->kind == TY_FLOAT && op == T_MINUS) { /* gcc's -0: see gxr_fsub_f64 */
		fprintf(o, "gxr_fsub_%s(", ot->name);
		emit_arg(e, l);
		fputs(", ", o);
		emit_arg(e, r);
		fputc(')', o);
		return;
	}
	if (ot == &ty_string) { /* + and bytewise order */
		paren = op == T_PLUS ? 0 : open_prec(e, P_REL, ctx);
		fputs(op == T_PLUS ? "gxr_str_cat(" : "gxr_str_cmp(", o);
		emit_arg(e, l);
		fputs(", ", o);
		emit_arg(e, r);
		if (op == T_PLUS)
			fprintf(o, ", %s)", at(e, line));
		else
			fprintf(o, ") %s 0", tok_text(op));
		close_prec(e, paren);
		return;
	}
	if (ot->kind == TY_INT) {
		switch (op) {
		case T_PLUS: case T_MINUS: case T_STAR: /* checked: overflow panics */
			fprintf(o, "gxr_ovf_%s_%s(", op == T_PLUS ? "add" : op == T_MINUS ? "sub" : "mul", sfx(ot));
			emit_arg(e, l);
			fputs(", ", o);
			emit_arg(e, r);
			fprintf(o, ", %s)", at(e, line));
			return;
		case T_ADDW: case T_SUBW: case T_MULW:
			if (wraps(ot)) { /* C's own + - * wrap: the plain operator */
				op = unwrap_op(op);
				break;
			}
			/* wrapping arithmetic: unsigned math, then convert back */
			paren = open_prec(e, P_UNARY, ctx);
			fprintf(o, "(%s)((%s)", ot->cname, wide(ot));
			emit_in(e, l, P_UNARY);
			fprintf(o, " %s (%s)", tok_text(unwrap_op(op)), wide(ot));
			emit_in(e, r, P_UNARY);
			fputc(')', o);
			close_prec(e, paren);
			return;
		case T_SLASH:
		case T_PERCENT:
			fprintf(o, "gxr_%s_%s(", op == T_SLASH ? "div" : "mod", sfx(ot));
			emit_arg(e, l);
			fputs(", ", o);
			emit_arg(e, r);
			fprintf(o, ", %s)", at(e, line));
			return;
		case T_SHL:
		case T_SHR:
			if (const_shift(r, ot)) {
				/* a C shift: << through unsigned (it would overflow signed), >> on
				 * the type (arithmetic for signed: asserted); narrow types come
				 * back from int */
				int conv = op == T_SHL ? !wraps(ot) : ot->bits < 32;

				paren = open_prec(e, conv ? P_UNARY : P_SHIFT, ctx);
				if (conv)
					fprintf(o, "(%s)(", ot->cname);
				if (op == T_SHL && conv)
					fprintf(o, "(%s)", wide(ot));
				if (op == T_SHL && conv)
					emit_in(e, l, P_UNARY);
				else
					emit_operand(e, l, ot, P_UNARY);
				fprintf(o, " %s ", tok_text(op));
				emit_expr(e, r);
				if (conv)
					fputc(')', o);
				close_prec(e, paren);
				return;
			}
			fprintf(o, "gxr_%s_%s_%c(", op == T_SHL ? "shl" : "shr", sfx(ot), r->ty->is_signed ? 'i' : 'u');
			emit_arg(e, l);
			fputs(", ", o);
			emit_arg(e, r);
			fprintf(o, ", %s)", at(e, line));
			return;
		case T_AMP: case T_PIPE: case T_CARET:
			if (ot->bits >= 32)
				break;
			paren = open_prec(e, P_UNARY, ctx); /* int, from the promotion: back to the type */
			fprintf(o, "(%s)(", ot->cname);
			emit_in(e, l, P_UNARY);
			fprintf(o, " %s ", tok_text(op));
			emit_in(e, r, P_UNARY);
			fputc(')', o);
			close_prec(e, paren);
			return;
		default:
			break;
		}
	}
	/* comparisons, && ||, float arithmetic, unsigned arithmetic that wraps,
	 * bitwise operators on types of int's width or more */
	paren = open_prec(e, op_prec(op), ctx);
	if (op_prec(op) >= P_BOR && op_prec(op) != P_EQ && op_prec(op) != P_REL && int_typed(l, ot) &&
	    int_typed(r, ot)) { /* arithmetic or bitwise on two ints in C: one cast types it */
		emit_operand(e, l, ot, operand_ctx(op, l, 0));
		fprintf(o, " %s ", tok_text(op));
		emit_in(e, r, operand_ctx(op, r, 1));
	} else {
		emit_in(e, l, operand_ctx(op, l, 0));
		fprintf(o, " %s ", tok_text(op));
		emit_in(e, r, operand_ctx(op, r, 1));
	}
	close_prec(e, paren);
}

/* a G function's C name */
static const char *fn_cname(struct emitter *e, const struct node *fn)
{
	const struct type *rt;

	if (fn->kind == N_CFN) /* the G body of C function NAME */
		return strfmt(e, "gxb_%s", fn->fn.name);
	if (fn->fn.test) /* test "name": gxtest_<module>_<number> */
		return strfmt(e, "gxtest_%d_%d", fn->line >> LINE_SHIFT, fn->fn.test);
	if (fn->fn.lit) /* a function literal: gxl_<module>_<line>_<column> */
		return strfmt(e, "gxl_%d_%d_%d", fn->line >> LINE_SHIFT, fn->line & LINE_MASK, fn->col);
	if (!fn->fn.recv) {
		const char *s = fn->line >> LINE_SHIFT ? /* another module: gx_<index>_NAME */
		                strfmt(e, "gx_%d_%s", fn->line >> LINE_SHIFT, fn->fn.name) :
		                strfmt(e, "gx_%s", fn->fn.name);

		return fn->fn.inst ? strfmt(e, "%s__g%d", s, fn->fn.inst) : s; /* an instance of a generic: gx_NAME__gN */
	}
	rt = fn->fn.recv->ty;
	if (rt->kind == TY_PTR)
		rt = rt->elem;
	/* by the C name after "gxs_", unique across modules */
	return strfmt(e, "gxm_%lu%s_%s", (unsigned long)strlen(rt->cname + 4), rt->cname + 4, fn->fn.name);
}

/* the function type of xs.sort's less, for slice type t */
static const struct type *sort_fn(struct emitter *e, const struct type *t)
{
	struct type *ps[2];

	ps[0] = ps[1] = t->elem;
	return type_fn(e->a, ps, 2, &ty_bool);
}

static void emit_fn_name(struct emitter *e, const struct node *fn)
{
	fputs(fn_cname(e, fn), e->o);
}

static void emit_error_value(struct emitter *e, const struct node *v);

static void emit_call(struct emitter *e, const struct node *n, int ctx)
{
	FILE *o = e->o;
	const struct node *callee = n->call.callee, *arg;
	const struct sym *y = callee->sym;

	if (!y && callee->kind == N_FIELD && !strcmp(callee->field.name, "list") && callee->field.base->ty &&
	    callee->field.base->ty->kind == TY_SLICE) {
		fprintf(o, "gxr_lfrom_%s(", slice_sfx(n->ty->elem)); /* list(xs): a new list of xs's elements */
		emit_arg(e, callee->field.base);
		fprintf(o, ", %s)", at(e, n->line));
		return;
	}
	if (n->sel) { /* v := ch.recv() opening a select arm: what that arm received */
		fprintf(o, "gxr_selgot_%s(&%s[%d], %s)", callee->field.base->ty->cname + strlen(CHAN_PREFIX), e->sel,
		        n->sel - 1, at(e, n->line));
		return;
	}
	if (callee->kind == N_FIELD && callee->field.base->ty && callee->field.base->ty->kind == TY_IFACE) { /* through its table */
		fprintf(o, "gxi_%s_%s(", type_mangle(e->a, callee->field.base->ty), callee->field.name);
		emit_arg(e, callee->field.base);
		for (arg = n->call.args; arg; arg = arg->next) {
			fputs(", ", o);
			emit_arg(e, arg);
		}
		fputc(')', o);
		return;
	}
	if (callee->ty && callee->ty->kind == TY_FN) { /* through a function value: f.code(f.ctx, args) */
		if (callee->kind == N_IDENT && !(callee->sym && callee->sym->kind == SYM_FN)) {
			emit_expr(e, callee);
			fputs(".code(", o);
			emit_expr(e, callee);
			fputs(".ctx", o);
		} else {
			fprintf(o, "gxr_call_%s(", callee->ty->cname);
			emit_arg(e, callee);
		}
		for (arg = n->call.args; arg; arg = arg->next) {
			fputs(", ", o);
			emit_arg(e, arg);
		}
		fputc(')', o);
		return;
	}
	if (callee->kind == N_TCHAN) { /* chan[T](cap) */
		fputs("gxr_chan_new(", o);
		emit_arg(e, n->call.args);
		fputs(", sizeof(", o);
		emit_type(e, n->ty->elem);
		fprintf(o, "), %s)", at(e, n->line));
		return;
	}
	if (!y && callee->kind == N_FIELD && callee->field.base->kind == N_ALIT && callee->field.base->alit.bare) {
		fprintf(o, "gxr_zero_%s(", slice_sfx(n->ty)); /* []T.zero(n) */
		emit_arg(e, n->call.args);
		fprintf(o, ", %s)", at(e, n->line));
		return;
	}
	if (!y && callee->kind == N_FIELD && callee->field.base->ty->kind == TY_SLICE &&
	    strcmp(callee->field.name, "sort") == 0) {
		fprintf(o, "gxr_sort_%s(", sort_sfx(e, callee->field.base->ty));
		emit_arg(e, callee->field.base);
		if (n->call.args) {
			fputs(", ", o);
			emit_arg(e, n->call.args);
		} else {
			fprintf(o, ", (%s){ gxr_lt_%s, NULL }", sort_fn(e, callee->field.base->ty)->cname,
			        sort_sfx(e, callee->field.base->ty));
		}
		fprintf(o, ", %s)", at(e, n->line));
		return;
	}
	if (!y && callee->kind == N_FIELD && callee->field.base->ty->kind == TY_SLICE &&
	    !strcmp(callee->field.name, "get")) { /* xs.get(i): gxr_sget_X(xs, i) */
		fprintf(o, "gxr_sget_%s(", slice_sfx(callee->field.base->ty));
		emit_expr(e, callee->field.base);
		fputs(", ", o);
		emit_arg(e, n->call.args);
		fputc(')', o);
		return;
	}
	if (!y && callee->kind == N_FIELD && callee->field.base->ty->kind == TY_SLICE &&
	    (!strcmp(callee->field.name, "pop") || !strcmp(callee->field.name, "clear") ||
	     !strcmp(callee->field.name, "take"))) {
		/* a list's own: gxr_lNAME_X(&*l, line); insert is emit_insert's */
		fprintf(o, "gxr_l%s_%s(", callee->field.name, slice_sfx(callee->field.base->ty));
		emit_addr(e, callee->field.base);
		fprintf(o, ", %s)", at(e, n->line));
		return;
	}
	if (!y) { /* string and map methods: gxr_str_NAME / gxr_mapNAME_X(receiver[, arg], line) */
		if (callee->field.base->ty->kind == TY_MAP)
			fprintf(o, "gxr_map%s_%s(", callee->field.name, map_sfx(callee->field.base->ty));
		else if (callee->field.base->ty == &ty_decimal)
			fprintf(o, "gxr_decm_%s(", callee->field.name);
		else if (callee->field.base->ty->kind == TY_CHAN)
			fprintf(o, "gxr_chan%s_%s(", callee->field.name, callee->field.base->ty->cname + strlen(CHAN_PREFIX));
		else if (callee->field.base->ty->kind == TY_SLICE && strcmp(callee->field.name, "cptr") == 0 &&
		         callee->field.base->ty->elem == &ty_u8)
			fputs("gxr_cptr(", o);
		else if (callee->field.base->ty->kind == TY_SLICE && strcmp(callee->field.name, "cptr") == 0)
			fprintf(o, "gxr_cptr_%s(", slice_sfx(callee->field.base->ty));
		else if (callee->field.base->ty->kind == TY_SLICE && strcmp(callee->field.name, "clone") == 0)
			fprintf(o, "gxr_clone_%s(", slice_sfx(callee->field.base->ty));
		else if (callee->field.base->ty->kind == TY_SLICE)
			fprintf(o, "gxr_%s(", callee->field.name); /* []string.join */
		else
			fprintf(o, "gxr_str_%s(", callee->field.name);
		emit_arg(e, callee->field.base);
		for (arg = n->call.args; arg; arg = arg->next) {
			fputs(", ", o);
			emit_arg(e, arg);
		}
		fprintf(o, ", %s)", at(e, n->line));
		return;
	}
	if (y->kind == SYM_TYPE) { /* conversion T(x) */
		const struct type *to = n->ty, *from = n->call.args->ty;

		if (to == &ty_string && n->call.args->next) {
			fputs("gxr_str_from_cn(", o);
			emit_arg(e, n->call.args);
			fputs(", ", o);
			emit_ix(e, n->call.args->next); /* any integer type; a negative one is too long */
			fprintf(o, ", %s)", at(e, n->line));
		} else if (to == &ty_string && from->kind == TY_SLICE) {
			fputs("gxr_str_from_bytes(", o);
			emit_arg(e, n->call.args);
			fprintf(o, ", %s)", at(e, n->line));
		} else if (to == &ty_string && from == &ty_u8) {
			fputs("gxr_str_from_byte(", o);
			emit_arg(e, n->call.args);
			fprintf(o, ", %s)", at(e, n->line));
		} else if (to == &ty_string) {
			fputs("gxr_str_from_c(", o);
			emit_arg(e, n->call.args);
			fprintf(o, ", %s)", at(e, n->line));
		} else if (to != from && (to == &ty_decimal || from == &ty_decimal)) {
			emit_dec_conv(e, n, to, from);
		} else if (to->kind == TY_INT && from->kind == TY_FLOAT) {
			fprintf(o, "gxr_f2i_%s(", sfx(to));
			emit_arg(e, n->call.args);
			fprintf(o, ", %s)", at(e, n->line));
		} else if (to == from) { /* T(x) of a T: x */
			emit_in(e, n->call.args, ctx);
		} else if (checked_conv(n)) {
			/* narrowing or a change of sign: the value must fit (u8%(x) truncates) */
			fprintf(o, "((%s)gxr_cv_%c(", to->cname, from->is_signed ? 's' : 'u');
			emit_arg(e, n->call.args);
			fprintf(o, ", %d, %d, %s))", to->bits, to->is_signed, at(e, n->line));
		} else {
			int paren = open_prec(e, P_UNARY, ctx);

			fputc('(', o);
			emit_type(e, to);
			fputc(')', o);
			emit_in(e, n->call.args, P_UNARY);
			close_prec(e, paren);
		}
		return;
	}
	if (y->kind == SYM_BUILTIN && strcmp(y->name, "panic") == 0) {
		fputs("gxr_upanic(", o);
		emit_arg(e, n->call.args);
		fprintf(o, ", %s)", at(e, n->line));
		return;
	}
	if (y->kind == SYM_BUILTIN && strcmp(y->name, "slab") == 0) { /* slab[T](): an empty one */
		fprintf(o, "gxr_slabnew_%s(%s)", map_sfx(n->ty), at(e, n->line));
		return;
	}
	if (y->kind == SYM_BUILTIN && strcmp(y->name, "lift") == 0) {
		if (is_region(n->ty)) {
			fprintf(o, "gxr_kept_%s(", copy_sfx(e, n->ty));
			emit_arg(e, n->call.args);
			fprintf(o, ", %s)", at(e, n->line));
		} else {
			emit_in(e, n->call.args, ctx);
		}
		return;
	}
	if (y->kind == SYM_BUILTIN && strcmp(y->name, "flush") == 0) {
		fputs("gxr_flush_r()", o);
		return;
	}
	if (y->kind == SYM_BUILTIN && strcmp(y->name, "bind") == 0) { /* { gxfb_F, ctx } */
		const struct node *f = n->call.args;
		const char *name = fn_cname(e, f->sym->decl);

		fprintf(o, "((%s){ gxfb_%s, ", n->ty->cname, name);
		if (bound_by_ptr(f->sym->decl)) {
			fputs("(void *)", o);
			emit_in(e, f->next, P_UNARY);
		} else {
			fprintf(o, "gxfv_%s(", name);
			emit_arg(e, f->next);
			fprintf(o, ", %s)", at(e, n->line));
		}
		fputs(" })", o);
		return;
	}
	if (y->kind == SYM_BUILTIN && strcmp(y->name, "parallel") == 0) { /* gxr_par_T(n, work, line) */
		const struct node *nn = n->call.args, *work = nn->next;

		fprintf(o, "gxr_par_%s(", type_mangle(e->a, work->ty->elem));
		emit_arg(e, nn);
		fputs(", ", o);
		emit_arg(e, work);
		fprintf(o, ", %s)", at(e, n->line));
		return;
	}
	if (y->kind == SYM_BUILTIN && strcmp(y->name, "yield") == 0) {
		fprintf(o, "gxr_yield(%s)", at(e, n->line));
		return;
	}
	if (y->kind == SYM_BUILTIN && strncmp(y->name, "wait_", 5) == 0) { /* wait_read(fd), wait_write_for(fd, ms) */
		fputs("gxr_waited(gxr_fd_wait(", o); /* ! : fails when cancelled, or (_for) timed out */
		emit_arg(e, n->call.args);
		fprintf(o, ", %d, ", y->name[5] == 'w');
		if (n->call.args->next)
			emit_arg(e, n->call.args->next);
		else
			fputs("-1", o);
		fprintf(o, ", %s))", at(e, n->line));
		return;
	}
	if (y->kind == SYM_BUILTIN && strcmp(y->name, "sleep") == 0) {
		fputs("gxr_waited(gxr_sleep(", o);
		emit_arg(e, n->call.args);
		fprintf(o, ", %s))", at(e, n->line));
		return;
	}
	if (y->kind == SYM_BUILTIN && strcmp(y->name, "error") == 0) { /* an Error value */
		emit_error_value(e, n);
		return;
	}
	if (y->kind == SYM_BUILTIN && strcmp(y->name, "cview") == 0) {
		fputs("gxr_cview(", o);
		emit_arg(e, n->call.args);
		fputs(", ", o);
		emit_ix(e, n->call.args->next);
		fprintf(o, ", %s)", at(e, n->line));
		return;
	}
	if (y->kind == SYM_CFN) {
		/* the fn C. declaration is the claim about C's types: cast the result to it
		 * (a C.x result names C's own type, and may be a struct, which can't be cast) */
		int cast = n->ty != &ty_void && n->ty->kind != TY_CNAME;

		if (cast) {
			fputs("((", o);
			emit_type(e, n->ty);
			fputc(')', o);
		}
		if (y->decl && y->decl->fn.blocking && !y->decl->fn.body)
			fprintf(o, "gxb_%s_blk(", y->name);
		else
			fprintf(o, "%s(", y->name);
		for (arg = n->call.args; arg; arg = arg->next) {
			const struct type *at = arg->ty && is_ptropt(arg->ty) ? arg->ty->elem : arg->ty;

			if (arg != n->call.args)
				fputs(", ", o);
			/* T ** arguments go as void *: C's const char ** and char ** don't mix,
			 * and G can't spell the const (the declaration is the claim) */
			if (at && at->kind == TY_PTR && (at->elem->kind == TY_PTR || is_ptropt(at->elem)))
				fputs("(void *)", o);
			emit_in(e, arg, P_UNARY);
		}
		if (y->decl && y->decl->fn.blocking && !y->decl->fn.body)
			fprintf(o, "%s%s)", n->call.args ? ", " : "", at(e, n->line));
		else
			fputs(cast ? "))" : ")", o);
		if (cast && y->decl && y->decl->fn.blocking && !y->decl->fn.body)
			fputc(')', o);
		return;
	}
	if (y->kind == SYM_BUILTIN && n->call.args &&
	    (n->call.args->ty == type_slice(e->a, &ty_u8) || n->call.args->ty == type_cslice(e->a, &ty_u8))) {
		fprintf(o, "gxr_%s(gxr_bytes_str(", y->name); /* print(b []u8): the bytes, not a copy */
		emit_arg(e, n->call.args);
		fputs("))", o);
		return;
	}
	if (y->kind == SYM_BUILTIN)
		fprintf(o, "gxr_%s", y->name);
	else
		emit_fn_name(e, y->decl);
	fputc('(', o);
	if (is_method(callee)) {
		emit_arg(e, callee->field.base); /* the receiver, already &x or *p as needed */
		if (n->call.args)
			fputs(", ", o);
	}
	for (arg = n->call.args; arg; arg = arg->next) {
		if (arg != n->call.args)
			fputs(", ", o);
		emit_arg(e, arg);
	}
	fputc(')', o);
}

/* An index or slice bound: any integer type. Narrower ones convert to size_t
 * as C does (a negative one becomes larger than any length, so it fails the
 * bounds check); 64-bit ones go through gxr_ix_ for 32-bit targets. */
static void emit_ix(struct emitter *e, struct node *n)
{
	const char *f = n->ty == &ty_i64 ? "gxr_ix_s(" : n->ty == &ty_u64 ? "gxr_ix_u(" : NULL;

	if (n->kind == N_INT)
		f = NULL; /* a constant: in range, and C converts it */
	if (f)
		fputs(f, e->o);
	emit_arg(e, n);
	if (f)
		fputc(')', e->o);
}

static void emit_slice(struct emitter *e, const struct node *n)
{
	FILE *o = e->o;

	if (n->slice.base->ty == &ty_string)
		fputs(n->slice.hi ? "gxr_str_slice(" : "gxr_str_from(", o);
	else
		fprintf(o, "%s%s(", n->slice.hi ? "gxr_sub_" : "gxr_from_", slice_sfx(n->slice.base->ty));
	emit_arg(e, n->slice.base);
	fputs(", ", o);
	if (n->slice.lo)
		emit_ix(e, n->slice.lo);
	else
		fputc('0', o);
	if (n->slice.hi) {
		fputs(", ", o);
		emit_ix(e, n->slice.hi);
	}
	fprintf(o, ", %s)", at(e, n->line));
}

/* One interpolation part as an gxr_str expression. */
static void emit_as_str(struct emitter *e, const struct node *x)
{
	FILE *o = e->o;
	const struct type *t = x->ty;

	if (t == &ty_string) {
		emit_arg(e, x);
	} else if (t == &ty_decimal) {
		fputs("gxr_fmt_dec(", o);
		emit_arg(e, x);
		fprintf(o, ", %s)", at(e, x->line));
	} else if (t == &ty_bool) {
		fputs("gxr_fmt_bool(", o);
		emit_arg(e, x);
		fputc(')', o);
	} else if (t->kind == TY_FLOAT) {
		fprintf(o, "gxr_fmt_f%d(", t->bits);
		emit_arg(e, x);
		fprintf(o, ", %s)", at(e, x->line));
	} else {
		fprintf(o, "gxr_fmt_%s((%s)", t->is_signed ? "i64" : "u64",
		        t->is_signed ? "int64_t" : "uint64_t");
		emit_in(e, x, P_UNARY);
		fprintf(o, ", %s)", at(e, x->line));
	}
}

/* ${x:spec}: x's text (in a base, or fixed/exponent for floats), then padded. */
static void emit_fmt(struct emitter *e, const struct node *n)
{
	FILE *o = e->o;
	const struct node *x = n->fmt.expr;
	const struct type *t = x->ty;
	char v = n->fmt.verb;

	if (n->fmt.width)
		fputs("gxr_pad(", o);
	if (t->kind == TY_INT && v && v != 'd') {
		fprintf(o, "gxr_fmt_radix_%s((%s)", t->is_signed ? "i64" : "u64", t->is_signed ? "int64_t" : "uint64_t");
		emit_in(e, x, P_UNARY);
		fprintf(o, ", %du, %d, %s)", v == 'b' ? 2 : v == 'o' ? 8 : 16, v == 'X', at(e, n->line));
	} else if (t == &ty_decimal && n->fmt.prec >= 0) {
		fputs("gxr_fmt_dec_fixed(", o);
		emit_arg(e, x);
		fprintf(o, ", %d, %s)", n->fmt.prec, at(e, n->line));
	} else if (t->kind == TY_FLOAT && (v || n->fmt.prec >= 0)) {
		fputs("gxr_fmt_fixed((double)", o);
		emit_in(e, x, P_UNARY);
		fprintf(o, ", %d, %d, %s)", n->fmt.prec >= 0 ? n->fmt.prec : 6, v == 'e', at(e, n->line));
	} else {
		emit_as_str(e, x);
	}
	if (n->fmt.width)
		fprintf(o, ", %d, %d, %d, %s)", n->fmt.width, n->fmt.left, n->fmt.zero, at(e, n->line));
}

/* "a${x}b" -> gxr_str_join(3, (gxr_str[3]){ "a", fmt(x), "b" }, line): one final allocation.
 * Compound arrays carry their size: tcc 0.9.27 refuses an unsized one whose first element is a
 * struct-valued expression ("index too large"). */
static void emit_interp(struct emitter *e, const struct node *n)
{
	FILE *o = e->o;
	const struct node *part;
	int count = 0;

	for (part = n->interp.parts; part; part = part->next)
		count++;
	fprintf(o, "gxr_str_join(%d, (gxr_str[%d]){ ", count, count);
	for (part = n->interp.parts; part; part = part->next) {
		if (part != n->interp.parts)
			fputs(", ", o);
		emit_as_str(e, part);
	}
	fprintf(o, " }, %s)", at(e, n->line));
}

/* C spelling of any type, pointers included ("char*"). */
static const char *ctype(struct emitter *e, const struct type *t)
{
	const char *inner;
	size_t n;
	char *s;

	if (is_bareopt(t))
		return ctype(e, t->elem);
	if (t->kind != TY_PTR)
		return t->cname;
	inner = ctype(e, t->elem);
	n = strlen(inner);
	s = arena_alloc(e->a, n + 2);
	memcpy(s, inner, n);
	s[n] = '*';
	s[n + 1] = '\0';
	return s;
}

static const char *slice_sfx(const struct type *t)
{
	return t->cname + strlen(SLICE_PREFIX);
}

/* the sort helper's suffix: a twin ([]const []U, the C type of [][]U) has
 * its own, its less function being of another C type */
static const char *sort_sfx(struct emitter *e, const struct type *t)
{
	return t->twin ? cat2(e, "t", type_mangle(e->a, t->elem)) : slice_sfx(t);
}

static const char *map_sfx(const struct type *t)
{
	return t->cname + strlen(MAP_PREFIX);
}

/* ---- maps ----
 * map[K]V is a pointer to a struct gxr_map, one core for every map type
 * (runtime_map); per type there is only its struct gxr_mapkind and typed
 * wrappers that pass it as a constant, which compilers inline away. */

static const char *own_fn(struct emitter *e, const struct type *t)
{
	return t == &ty_string ? "gxr_copy_str" : cat2(e, "gxr_own_", copy_sfx(e, t));
}

/* gxr_osize_X(v): the bytes own_fn(X) allocates for v, each allocation
 * rounded as gxr_alloc rounds it (a map sizes an entry's block with it) */
static const char *osize_fn(struct emitter *e, const struct type *t)
{
	return t == &ty_string ? "gxr_osize_str" : cat2(e, "gxr_osize_", copy_sfx(e, t));
}

/* gxr_place_X(&v, &p): what gxr_own_X would copy, copied to p on (p
 * advanced by gxr_osize_X(&v)): an entry's block filled without an arena */
static const char *place_fn(struct emitter *e, const struct type *t)
{
	return t == &ty_string ? "gxr_place_str" : cat2(e, "gxr_place_", copy_sfx(e, t));
}

/* Has this helper been written yet? (helpers shared by map types) */
static int once(struct emitter *e, const char *name)
{
	struct done { struct done *next; const char *name; } *d;
	static struct done *written;

	for (d = written; d; d = d->next)
		if (strcmp(d->name, name) == 0)
			return 0;
	d = arena_alloc(e->a, sizeof *d);
	d->name = name;
	d->next = written;
	written = d;
	return 1;
}

/* gxr_vown_V: a V's strings and slices copied into the current arena, in
 * place (through a void pointer, as the map and channel cores call it) */
static void emit_vown(struct emitter *e, const struct type *t)
{
	const char *vs = type_mangle(e->a, t), *V = ctype(e, t);

	if (is_owned(t) && once(e, cat2(e, "gxr_vown_", vs))) {
		fprintf(e->o, "static void gxr_vown_%s(void *v, int line)\n{\n\t*(%s *)v = %s(*(%s *)v, line);\n}\n", vs, V,
		        own_fn(e, t), V);
		fprintf(e->o, "static size_t gxr_vsize_%s(const void *v)\n{\n\treturn %s((const %s *)v);\n}\n", vs,
		        osize_fn(e, t), V);
		fprintf(e->o, "static void gxr_vplace_%s(void *v, char **p)\n{\n\t%s((%s *)v, p);\n}\n", vs,
		        place_fn(e, t), V);
	}
}

/* chan[T]: typed wrappers of the core (runtime/tasks.c) */
static void emit_chan_ops(struct emitter *e, const struct type *t)
{
	FILE *o = e->o;
	const char *S = t->cname + strlen(CHAN_PREFIX), *X = t->cname, *V = ctype(e, t->elem);
	const struct type *ot = type_option(e->a, t->elem);

	emit_vown(e, t->elem);
	if (once(e, "gxr_cancel_error")) /* defined after the library (gxr_err) */
		fputs("static gxs_Error gxr_cancel_error(void);\nstatic gxs_Error gxr_timeout_error(void);\n"
		      "static inline gxr_res_void gxr_waited(int r);\n", o);
	/* send: ! (fails, not sent, when the task is cancelled; send_for: or
	 * when ms milliseconds pass first) */
	fprintf(o, "static inline gxr_res_void gxr_chansend_for_%s(%s c, %s v, int64_t ms, int line)\n{\n", S, X, V);
	if (is_owned(t->elem))
		fprintf(o, "\treturn gxr_waited(gxr_chan_send(c, &v, gxr_chan_own(gxr_vown_%s, &v, line), ms, line));\n}\n",
		        type_mangle(e->a, t->elem));
	else
		fputs("\treturn gxr_waited(gxr_chan_send(c, &v, NULL, ms, line));\n}\n", o);
	fprintf(o, "static inline gxr_res_void gxr_chansend_%s(%s c, %s v, int line)\n{\n"
	           "\treturn gxr_chansend_for_%s(c, v, -1, line);\n}\n", S, X, V, S);
	/* recv: !?T (none: closed and empty; fails when the task is cancelled,
	 * or recv_for's time runs out) */
	{
		const char *R = type_result(e->a, (struct type *)ot)->cname;

		fprintf(o, "static inline %s gxr_chanrecv_for_%s(%s c, int64_t ms, int line)\n{\n\t%s v;\n\tstruct gxr_chunk *own;\n"
		           "\tint r = gxr_chan_recv(c, &v, &own, ms, line);\n"
		           "\tif (r < 0)\n\t\treturn (%s){ .ok = false, .err = r == -1 ? gxr_cancel_error() : gxr_timeout_error() };\n",
		        R, S, X, V, R);
		if (is_bareopt(ot)) { /* a chan[id[T]]: the handle, or 0 once closed */
			fprintf(o, "\treturn (%s){ .ok = true, .val = r ? v : 0 };\n}\n", R);
		} else {
			fprintf(o, "\tif (!r)\n\t\treturn (%s){ .ok = true, .val = (%s){ .ok = false } };\n", R, ot->cname);
			if (is_owned(t->elem)) /* out of the channel's copy into the current arena */
				fprintf(o, "\tv = %s(v, line);\n\tgxr_chunks_free(own, gxr_pool_debug());\n", own_fn(e, t->elem));
			fprintf(o, "\treturn (%s){ .ok = true, .val = (%s){ .ok = true, .val = v } };\n}\n", R, ot->cname);
		}
		fprintf(o, "static inline %s gxr_chanrecv_%s(%s c, int line)\n{\n\treturn gxr_chanrecv_for_%s(c, -1, line);\n}\n",
		        R, S, X, S);
	}
	fprintf(o, "static inline void gxr_chanclose_%s(%s c, int line)\n{\n\t(void)line;\n\tgxr_chan_close(c);\n}\n",
	        S, X);
	/* what a select's receive arm got: ?T (none: closed) */
	/* (read after the test: a closed channel's arm holds nothing) */
	fprintf(o, "static inline %s gxr_selgot_%s(struct gxr_selarm *a, int line)\n{\n\t%s v;\n\t(void)line;\n",
	        ot->cname, S, V);
	if (is_bareopt(ot)) {
		fprintf(o, "\tif (a->closed)\n\t\treturn 0;\n\tv = *(%s *)a->v;\n\treturn v;\n}\n", V);
	} else {
		fprintf(o, "\tif (a->closed)\n\t\treturn (%s){ .ok = false };\n\tv = *(%s *)a->v;\n", ot->cname, V);
		if (is_owned(t->elem))
			fprintf(o, "\tv = %s(v, line);\n\tgxr_chunks_free(a->got, gxr_pool_debug());\n\ta->got = NULL;\n",
			        own_fn(e, t->elem));
		fprintf(o, "\treturn (%s){ .ok = true, .val = v };\n}\n", ot->cname);
	}
}

/* per key type K: hash and equality; per owned value type V: its copy into
 * the current arena, as the core calls them (through void pointers) */
static void emit_map_kinds(struct emitter *e, const struct type *t)
{
	FILE *o = e->o;
	const char *K = ctype(e, t->key), *ks = type_mangle(e->a, t->key);

	if (once(e, cat2(e, "gxr_hash_", ks))) {
		if (t->key == &ty_decimal) /* equal values hash alike: 1.0 and 1.00 */
			fputs("static uint64_t gxr_hash_dec(const void *k, const struct gxr_map *m)\n{\n"
			      "\tgxr_dec d = gxr_dec_key(*(const gxr_dec *)k);\n"
			      "\tuint32_t w[5];\n"
			      "\tw[0] = d.c[0];\n\tw[1] = d.c[1];\n\tw[2] = d.c[2];\n\tw[3] = d.scale;\n\tw[4] = d.neg;\n"
			      "\treturn gxr_hash_bytes(w, sizeof w, m);\n}\n"
			      "static bool gxr_keq_dec(const void *a, const void *b)\n{\n"
			      "\treturn gxr_dec_cmp(*(const gxr_dec *)a, *(const gxr_dec *)b) == 0;\n}\n", o);
		else if (t->key == &ty_string)
			fputs("static uint64_t gxr_hash_str(const void *k, const struct gxr_map *m)\n{\n"
			      "\treturn gxr_hash_bytes(((const gxr_str *)k)->ptr, ((const gxr_str *)k)->len, m);\n}\n"
			      "static bool gxr_keq_str(const void *a, const void *b)\n{\n"
			      "\treturn gxr_str_eq(*(const gxr_str *)a, *(const gxr_str *)b);\n}\n"
			      "static void gxr_kown_str(void *k, char **p)\n{\n"
			      "\tgxr_place_str((gxr_str *)k, p);\n}\n"
			      "static size_t gxr_ksize_str(const void *k)\n{\n"
			      "\treturn gxr_osize_str((const gxr_str *)k);\n}\n", o);
		else /* integers, bools, pointers (by address) */
			fprintf(o, "static uint64_t gxr_hash_%s(const void *k, const struct gxr_map *m)\n{\n"
			           "\treturn gxr_hash_word((uint64_t)%s*(%s const *)k, m);\n}\n"
			           "static bool gxr_keq_%s(const void *a, const void *b)\n{\n"
			           "\treturn *(%s const *)a == *(%s const *)b;\n}\n",
			        ks, t->key->kind == TY_PTR ? "(uintptr_t)" : "", K, ks, K, K);
	}
	emit_vown(e, t->elem);
}

static void emit_map_ops(struct emitter *e, const struct type *t)
{
	FILE *o = e->o;
	const char *S = map_sfx(t), *X = t->cname, *K = ctype(e, t->key), *V = ctype(e, t->elem);
	const char *ks = type_mangle(e->a, t->key), *vs = type_mangle(e->a, t->elem);
	const struct type *kt = type_slice(e->a, t->key);

	if (t->slab) { /* no hash: the handle names the slot */
		emit_vown(e, t->elem);
		fprintf(o, "static const struct gxr_mapkind gxr_mk_%s = { sizeof(uint64_t), sizeof(%s), NULL, NULL, NULL, ",
		        S, V);
	} else {
		emit_map_kinds(e, t);
		fprintf(o, "static const struct gxr_mapkind gxr_mk_%s = { sizeof(%s), sizeof(%s), gxr_hash_%s, gxr_keq_%s, %s, ",
		        S, K, V, ks, ks, t->key == &ty_string ? "gxr_kown_str" : "NULL");
	}
	if (is_owned(t->elem))
		fprintf(o, "gxr_vplace_%s, ", vs);
	else
		fputs("NULL, ", o);
	fputs(!t->slab && t->key == &ty_string ? "gxr_ksize_str, " : "NULL, ", o);
	if (is_owned(t->elem))
		fprintf(o, "gxr_vsize_%s };\n", vs);
	else
		fputs("NULL };\n", o);
	fprintf(o, "static inline %s gxr_mapkey_%s(%s m, size_t i) { return ((%s *)m->keys)[i]; }\n", K, S, X, K);
	fprintf(o, "static inline %s gxr_mapval_%s(%s m, size_t i) { return ((%s *)m->vals)[i]; }\n", V, S, X, V);
	if (t->cell) /* one slot, entry 0: no hash once it is filled */
		fprintf(o, "static inline void gxr_mapput_%s(%s m, %s k, %s v, int line)\n{\n"
		           "\tif (m->n)\n\t\tgxr_map_replace(&gxr_mk_%s, m, 0, &v, line);\n"
		           "\telse\n\t\tgxr_map_put(&gxr_mk_%s, m, &k, &v, line);\n}\n", S, X, K, V, S, S);
	else
		fprintf(o, "static inline void gxr_mapput_%s(%s m, %s k, %s v, int line)\n{\n"
		           "\tgxr_map_put(&gxr_mk_%s, m, &k, &v, line);\n}\n", S, X, K, V, S);
	if (t->cell) { /* c[], and x := c[] in place: the slot */
		fprintf(o, "static inline %s *gxr_mapat_%s(%s m, %s k, int line)\n{\n"
		           "\t(void)k;\n\t(void)line;\n\treturn (%s *)m->vals;\n}\n", V, S, X, K, V);
		fprintf(o, "static inline size_t gxr_mapentry_%s(%s m, %s k, int line)\n{\n"
		           "\t(void)m;\n\t(void)k;\n\t(void)line;\n\treturn 0;\n}\n", S, X, K);
	} else if (t->slab) { /* s[h]: the slot table, then the entry; no hash, no key by address */
		fprintf(o, "static inline size_t gxr_mapentry_%s(%s m, uint64_t h, int line)\n{\n"
		           "\tuint32_t slot = (uint32_t)(h >> 32);\n"
		           "\tif (slot >= m->n || ((const uint64_t *)m->keys)[slot] != h)\n"
		           "\t\tgxr_panic(line, \"stale or foreign id\");\n"
		           "\treturn slot;\n}\n", S, X);
		fprintf(o, "static inline %s *gxr_mapat_%s(%s m, uint64_t h, int line)\n{\n"
		           "\treturn (%s *)m->vals + gxr_mapentry_%s(m, h, line);\n}\n", V, S, X, V, S);
	} else {
		fprintf(o, "static inline %s *gxr_mapat_%s(%s m, %s k, int line)\n{\n"
		           "\treturn gxr_map_at(&gxr_mk_%s, m, &k, line);\n}\n", V, S, X, K, S);
		fprintf(o, "static inline size_t gxr_mapentry_%s(%s m, %s k, int line)\n{\n" /* x := m[k] in place */
		           "\tsize_t x = gxr_map_find(&gxr_mk_%s, m, &k);\n"
		           "\tif (!x)\n\t\tgxr_panic(line, \"map key not found\");\n"
		           "\treturn x - 1;\n}\n", S, X, K, S);
	}
	if (t->slab) {
		fprintf(o, "static inline %s gxr_slabnew_%s(int line)\n{\n\treturn gxr_slab_new(line);\n}\n", X, S);
		fprintf(o, "static inline uint64_t gxr_mapadd_%s(%s m, %s v, int line)\n{\n", S, X, V);
		if (emit_prov && has_ref_(t->elem, 1)) /* -P: as emit_map_assign checks a map's value */
			fprintf(o, "\t%s\n", prov_stmt_(e, t->elem, 1, "gxr_prov_dst(m, NULL, line)", "v", "line"));
		fprintf(o, "\treturn gxr_slab_add(&gxr_mk_%s, m, &v, line);\n}\n", S);
		fprintf(o, "static inline bool gxr_mapremove_%s(%s m, uint64_t h, int line)\n{\n"
		           "\treturn gxr_slab_remove(m, h, line);\n}\n", S, X);
	}
	if (is_owned(t->elem)) /* m[k] as a value: a copy in the current arena */
		fprintf(o, "static inline %s gxr_mapread_%s(%s m, %s k, int line)\n{\n"
		           "\treturn %s(*gxr_mapat_%s(m, k, line), line);\n}\n", V, S, X, K, own_fn(e, t->elem), S);
	if (t->slab)
		fprintf(o, "static inline bool gxr_maphas_%s(%s m, uint64_t h, int line)\n{\n"
		           "\t(void)line;\n\treturn gxr_slab_find(m, h) != 0;\n}\n", S, X);
	else
		fprintf(o, "static inline bool gxr_maphas_%s(%s m, %s k, int line)\n{\n"
		           "\t(void)line;\n\treturn gxr_map_find(&gxr_mk_%s, m, &k) != 0;\n}\n", S, X, K, S);
	if (!t->slab) /* m.remove(k): whether the key was there */
		fprintf(o, "static inline bool gxr_mapremove_%s(%s m, %s k, int line)\n{\n"
		           "\t(void)line;\n\treturn gxr_map_delete(&gxr_mk_%s, m, &k);\n}\n", S, X, K, S);
	fprintf(o, "static inline %s gxr_mapnew_%s(size_t n, %s const *k, %s const *v, int line)\n{\n"
	           "\t%s m = gxr_map_new(line);\n"
	           "\tsize_t i;\n"
	           "\tfor (i = 0; i < n; i++)\n\t\tgxr_mapput_%s(m, k[i], v[i], line);\n"
	           "\treturn m;\n}\n", X, S, K, V, X, S);
	fprintf(o, "static inline %s gxr_mapkeys_%s(%s m, int line)\n{\n"
	           "\t%s r = { NULL, 0, 0, NULL };\n"
	           "\tsize_t i;\n"
	           "\tfor (i = 0; i < m->n; i++)\n"
	           "\t\tif (!m->dead[i])\n\t\t\tgxr_push_%s(&r, %s, line);\n"
	           "\treturn r;\n}\n", kt->cname, S, X, kt->cname, slice_sfx(kt),
	        strfmt(e, t->key == &ty_string ? "gxr_copy_str(gxr_mapkey_%s(m, i), line)" : "gxr_mapkey_%s(m, i)", S));
}

/* m.get(k): after the !T/?T typedefs; the value is copied out */
static void emit_map_get(struct emitter *e, const struct type *t)
{
	const struct type *ot = type_option(e->a, t->elem);
	const char *S = map_sfx(t);

	fputs("static inline ", e->o);
	emit_type(e, ot);
	fprintf(e->o, " gxr_mapget_%s(%s m, %s k, int line)\n{\n"
	              "\tsize_t x = gxr_map_find(&gxr_mk_%s, m, &k);\n"
	              "\t(void)line;\n", S, t->cname, ctype(e, t->key), S);
	if (is_bareopt(ot))
		fprintf(e->o, "\treturn x ? gxr_mapval_%s(m, x - 1) : %s;\n}\n", S, bare_none(ot));
	else if (is_owned(t->elem))
		fprintf(e->o, "\tif (!x)\n\t\treturn (%s){ .ok = false };\n"
		              "\treturn (%s){ .ok = true, .val = %s(gxr_mapval_%s(m, x - 1), line) };\n}\n",
		        ot->cname, ot->cname, own_fn(e, t->elem), S);
	else
		fprintf(e->o, "\tif (!x)\n\t\treturn (%s){ .ok = false };\n"
		              "\treturn (%s){ .ok = true, .val = gxr_mapval_%s(m, x - 1) };\n}\n",
		        ot->cname, ot->cname, S);
}

/* gxr_own_X: copies the strings and slices of a value (not what its pointers
 * and maps refer to) into the current arena: what a map owns of it. */
/* gxr_osize_X: what gxr_own_X allocates (GXR_ALIGN-rounded), to size an
 * entry's block in one go; must follow emit_owns allocation by allocation */
static void emit_osizes(struct emitter *e, int pass)
{
	FILE *o = e->o;
	struct type *t;
	struct field *f;

	for (t = type_slice_first(); t; t = t->lnext) {
		const char *X = t->cname, *x = copy_sfx(e, t);
		if (!pass) {
			fprintf(o, "static inline size_t gxr_osize_%s(const %s *v);\n", x, X);
			fprintf(o, "static inline void gxr_place_%s(%s *v, char **p);\n", x, X);
			continue;
		}
		fprintf(o, "static inline size_t gxr_osize_%s(const %s *v)\n", x, X);
		fputs("{\n\tsize_t n;\n", o);
		if (is_owned(t->elem))
			fputs("\tsize_t i;\n", o);
		fputs("\tif (!v->len)\n\t\treturn 0;\n\tn = gxr_osize_round(v->len * sizeof *v->ptr);\n", o);
		if (is_owned(t->elem))
			fprintf(o, "\tfor (i = 0; i < v->len; i++)\n\t\tn += %s(&v->ptr[i]);\n", osize_fn(e, t->elem));
		fputs("\treturn n;\n}\n", o);
		fprintf(o, "static inline void gxr_place_%s(%s *v, char **p)\n{\n", x, X);
		if (is_owned(t->elem))
			fputs("\tsize_t i;\n", o);
		fprintf(o, "\tif (!v->len) {\n\t\t*v = (%s){ NULL, 0, 0, NULL };\n\t\treturn;\n\t}\n"
		           "\tmemcpy(*p, v->ptr, v->len * sizeof *v->ptr);\n"
		           "\tv->ptr = (void *)*p;\n\tv->cap = v->len;\n\tv->a = NULL;\n"
		           "\t*p += gxr_osize_round(v->len * sizeof *v->ptr);\n", X);
		if (is_owned(t->elem))
			fprintf(o, "\tfor (i = 0; i < v->len; i++)\n\t\t%s(&v->ptr[i], p);\n", place_fn(e, t->elem));
		fputs("}\n", o);
	}
	for (t = type_wrapped_first(); t; t = t->wnext) {
		const char *X = t->cname, *x;
		if (t->kind != TY_OPTION || is_bareopt(t) || !is_owned(t))
			continue;
		x = copy_sfx(e, t);
		fprintf(o, "static inline size_t gxr_osize_%s(const %s *v)%s\n", x, X, pass ? "" : ";");
		if (pass)
			fprintf(o, "{\n\treturn v->ok ? %s(&v->val) : 0;\n}\n", osize_fn(e, t->elem));
		fprintf(o, "static inline void gxr_place_%s(%s *v, char **p)%s\n", x, X, pass ? "" : ";");
		if (pass)
			fprintf(o, "{\n\tif (v->ok)\n\t\t%s(&v->val, p);\n}\n", place_fn(e, t->elem));
	}
	for (t = type_struct_first(); t; t = t->snext) {
		const char *X = t->cname, *x;
		if (!is_owned(t))
			continue;
		x = copy_sfx(e, t);
		if (!pass) {
			fprintf(o, "static inline size_t gxr_osize_%s(const %s *v);\n", x, X);
			fprintf(o, "static inline void gxr_place_%s(%s *v, char **p);\n", x, X);
			continue;
		}
		fprintf(o, "static inline size_t gxr_osize_%s(const %s *v)\n", x, X);
		fputs("{\n\tsize_t n = 0;\n", o);
		for (f = t->fields; f; f = f->next)
			if (is_owned(f->type)) {
				if (t->kind == TY_ENUM)
					fprintf(o, "\tif (v->tag == %s)\n\t\tn += %s(&v->u.v_%s);\n", tag_of(e, t, f->name),
					        osize_fn(e, f->type), f->name);
				else
					fprintf(o, "\tn += %s(&v->f_%s);\n", osize_fn(e, f->type), f->name);
			}
		fputs("\treturn n;\n}\n", o);
		fprintf(o, "static inline void gxr_place_%s(%s *v, char **p)\n{\n", x, X);
		for (f = t->fields; f; f = f->next)
			if (is_owned(f->type)) {
				if (t->kind == TY_ENUM)
					fprintf(o, "\tif (v->tag == %s)\n\t\t%s(&v->u.v_%s, p);\n", tag_of(e, t, f->name),
					        place_fn(e, f->type), f->name);
				else
					fprintf(o, "\t%s(&v->f_%s, p);\n", place_fn(e, f->type), f->name);
			}
		fputs("}\n", o);
	}
}

static void emit_owns(struct emitter *e, int pass)
{
	FILE *o = e->o;
	struct type *t;
	struct field *f;

	for (t = type_slice_first(); t; t = t->lnext) {
		fprintf(o, "static inline %s gxr_own_%s(%s v, int line)%s\n", t->cname, copy_sfx(e, t), t->cname,
		        pass ? "" : ";");
		if (!pass)
			continue;
		fprintf(o, "{\n\t%s r = { NULL, 0, 0, NULL };\n", t->cname);
		if (is_owned(t->elem))
			fputs("\tsize_t i;\n", o);
		fputs("\tif (!v.len)\n\t\treturn r;\n"
		      "\tr.ptr = gxr_alloc(v.len * sizeof *r.ptr, line);\n"
		      "\tmemcpy(r.ptr, v.ptr, v.len * sizeof *r.ptr);\n", o);
		if (is_owned(t->elem))
			fprintf(o, "\tfor (i = 0; i < v.len; i++)\n\t\tr.ptr[i] = %s(r.ptr[i], line);\n", own_fn(e, t->elem));
		fputs("\tr.len = r.cap = v.len;\n\treturn r;\n}\n", o);
	}
	for (t = type_wrapped_first(); t; t = t->wnext) {
		if (t->kind != TY_OPTION || is_bareopt(t) || !is_owned(t))
			continue;
		fprintf(o, "static inline %s gxr_own_%s(%s v, int line)%s\n", t->cname, copy_sfx(e, t), t->cname,
		        pass ? "" : ";");
		if (pass)
			fprintf(o, "{\n\tif (v.ok)\n\t\tv.val = %s(v.val, line);\n\treturn v;\n}\n", own_fn(e, t->elem));
	}
	for (t = type_struct_first(); t; t = t->snext) {
		int split;

		if (!is_owned(t))
			continue;
		/* an enum with a variant that owns nothing: the test of the tag is
		 * inline, the copy is not (gcc leaves the whole function out of
		 * line for the rare string, and every read of a scalar pays the call) */
		split = t->kind == TY_ENUM;
		if (split) {
			split = 0;
			for (f = t->fields; f; f = f->next)
				if (!is_owned(f->type))
					split = 1;
		}
		if (split) {
			fprintf(o, "static %s gxr_ownx_%s(%s v, int line)%s\n", t->cname, copy_sfx(e, t), t->cname,
			        pass ? "" : ";");
			if (pass) {
				fputs("{\n", o);
				for (f = t->fields; f; f = f->next)
					if (is_owned(f->type))
						fprintf(o, "\tif (v.tag == %s)\n\t\tv.u.v_%s = %s(v.u.v_%s, line);\n",
						        tag_of(e, t, f->name), f->name, own_fn(e, f->type), f->name);
				fputs("\treturn v;\n}\n", o);
			}
			fprintf(o, "static inline %s gxr_own_%s(%s v, int line)%s\n", t->cname, copy_sfx(e, t), t->cname,
			        pass ? "" : ";");
			if (pass) {
				const char *sep = "";

				fputs("{\n\tif (", o);
				for (f = t->fields; f; f = f->next)
					if (is_owned(f->type)) {
						fprintf(o, "%sv.tag != %s", sep, tag_of(e, t, f->name));
						sep = " && ";
					}
				fprintf(o, ")\n\t\treturn v;\n\treturn gxr_ownx_%s(v, line);\n}\n", copy_sfx(e, t));
			}
			continue;
		}
		fprintf(o, "static inline %s gxr_own_%s(%s v, int line)%s\n", t->cname, copy_sfx(e, t), t->cname,
		        pass ? "" : ";");
		if (!pass)
			continue;
		fputs("{\n", o);
		for (f = t->fields; f; f = f->next) {
			if (!is_owned(f->type))
				continue;
			if (t->kind == TY_ENUM)
				fprintf(o, "\tif (v.tag == %s)\n\t\tv.u.v_%s = %s(v.u.v_%s, line);\n",
				        tag_of(e, t, f->name), f->name, own_fn(e, f->type), f->name);
			else
				fprintf(o, "\tv.f_%s = %s(v.f_%s, line);\n", f->name, own_fn(e, f->type), f->name);
		}
		fputs("\treturn v;\n}\n", o);
	}
}

/* Per-element-type helpers. A subslice's capacity is its length, so pushing
 * onto a view always reallocates and never overwrites the parent. A push or
 * extend writes in place only at the end of what its storage holds
 * (gxr_used): onto a copy that another copy has pushed past, it reallocates
 * too, so no copy or view ever sees another's push. */
static void emit_slice_ops(struct emitter *e, const struct type *t)
{
	FILE *o = e->o;
	const char *X = t->cname, *S = slice_sfx(t), *T = ctype(e, t->elem);

	fprintf(o, "static inline %s *gxr_at_%s(%s s, size_t i, int line)\n{\n"
	           "\tif (i >= s.len)\n\t\tgxr_panic_idx(line, \"index\", i, s.len);\n"
	           "\treturn &s.ptr[i];\n}\n", T, S, X);
	fprintf(o, "static inline %s gxr_sub_%s(%s s, size_t lo, size_t hi, int line)\n{\n"
	           "\tif (lo > hi || hi > s.len)\n\t\tgxr_panic_sub(line, \"slice\", lo, hi, s.len);\n"
	           "\treturn (%s){ s.ptr + lo, hi - lo, hi - lo, s.a };\n}\n", X, S, X, X);
	fprintf(o, "static inline %s gxr_from_%s(%s s, size_t lo, int line)\n{\n"
	           "\treturn gxr_sub_%s(s, lo, s.len, line);\n}\n", X, S, X, S);
	fprintf(o, "static inline void gxr_push_%s(%s *s, %s v, int line)\n{\n"
	           "\tif (s->len == s->cap || *gxr_used(s->ptr) != s->len) { /* full, or behind another copy */\n"
	           "\t\tsize_t cap = s->len < s->cap ? s->cap : s->cap ? s->cap * 2 : 4;\n"
	           "\t\t%s *p;\n"
	           "\t\tif (s->cap > SIZE_MAX / 2 / sizeof *p)\n"
	           "\t\t\tgxr_panic(line, \"slice too large\");\n"
	           "\t\tif (!s->a)\n"
	           "\t\t\ts->a = gxr_pool_of(gxr_cur);\n"
	           "\t\tp = (%s *)(void *)((char *)gxr_alloc_in(s->a ? s->a : gxr_cur, GXR_ALIGN + cap * sizeof *p, line) +\n"
	           "\t\t                   GXR_ALIGN);\n"
	           "\t\tif (s->len)\n"
	           "\t\t\tmemcpy(p, s->ptr, s->len * sizeof *p);\n"
	           "\t\ts->ptr = p;\n"
	           "\t\ts->cap = cap;\n"
	           "\t}\n"
	           "\ts->ptr[s->len++] = v;\n"
	           "\t*gxr_used(s->ptr) = s->len;\n}\n", S, X, T, T, T);
	fprintf(o, "static inline void gxr_push_in_%s(%s *s, %s v, int line, struct gxr_arena *a)\n{\n"
	           "\tstruct gxr_arena *const sv = gxr_cur;\n"
	           "\tgxr_cur = a;\n"
	           "\tgxr_push_%s(s, v, line);\n"
	           "\tgxr_cur = sv;\n}\n", S, X, T, S);
	/* xs.extend(ys): v may be xs itself; a reallocation leaves the old copy intact */
	fprintf(o, "static inline void gxr_extend_%s(%s *s, %s const *v, size_t n, int line, struct gxr_arena *a)\n{\n"
	           "\tif (!n)\n"
	           "\t\treturn;\n"
	           "\tif (n > s->cap - s->len || *gxr_used(s->ptr) != s->len) { /* too small, or behind another copy */\n"
	           "\t\tstruct gxr_arena *const sv = gxr_cur;\n"
	           "\t\tsize_t cap = s->cap ? s->cap : 4;\n"
	           "\t\t%s *p;\n"
	           "\t\tif (n > SIZE_MAX / sizeof *p - s->len)\n"
	           "\t\t\tgxr_panic(line, \"slice too large\");\n"
	           "\t\twhile (cap < s->len + n)\n"
	           "\t\t\tcap = cap > SIZE_MAX / 2 / sizeof *p ? s->len + n : cap * 2;\n"
	           "\t\tif (cap > (SIZE_MAX - GXR_ALIGN) / sizeof *p)\n"
	           "\t\t\tgxr_panic(line, \"slice too large\");\n"
	           "\t\tif (!s->a)\n"
	           "\t\t\ts->a = gxr_pool_of(a);\n"
	           "\t\tgxr_cur = s->a ? s->a : a;\n"
	           "\t\tp = (%s *)(void *)((char *)gxr_alloc(GXR_ALIGN + cap * sizeof *p, line) + GXR_ALIGN);\n"
	           "\t\tgxr_cur = sv;\n"
	           "\t\tif (s->len)\n"
	           "\t\t\tmemcpy(p, s->ptr, s->len * sizeof *p);\n"
	           "\t\ts->ptr = p;\n"
	           "\t\ts->cap = cap;\n"
	           "\t}\n"
	           "\tmemcpy(s->ptr + s->len, v, n * sizeof *v);\n"
	           "\ts->len += n;\n"
	           "\t*gxr_used(s->ptr) = s->len;\n}\n", S, X, T, T, T);
	if (t->elem == &ty_u8) { /* print(b): the bytes as a string; s.bytes(): the string's bytes, read-only */
		fputs("static inline gxr_str gxr_bytes_str(gxr_slice_u8 b) { return (gxr_str){ (char *)b.ptr, b.len }; }\n", o);
		fputs("static inline gxr_slice_u8 gxr_str_bytes(gxr_str s, int line)\n"
		      "{\n\t(void)line;\n\treturn (gxr_slice_u8){ (uint8_t *)s.ptr, s.len, s.len, NULL };\n}\n", o);
	}
	fprintf(o, "static inline %s gxr_clone_%s(%s s, int line)\n{\n" /* xs.clone(): a writable copy */
	           "\t%s r = { NULL, 0, 0, NULL };\n"
	           "\tr.a = gxr_pool_of(gxr_cur);\n"
	           "\tif (!s.len)\n\t\treturn r;\n"
	           "\tr.ptr = gxr_alloc(s.len * sizeof *r.ptr, line);\n"
	           "\tmemcpy(r.ptr, s.ptr, s.len * sizeof *r.ptr);\n"
	           "\tr.len = r.cap = s.len;\n"
	           "\treturn r;\n}\n", X, S, X, X);
	fprintf(o, "static inline %s gxr_zero_%s(int64_t n, int line)\n{\n"
	           "\t%s s = { NULL, 0, 0, NULL };\n"
	           "\tif (n < 0)\n"
	           "\t\tgxr_panic(line, \"zero(n): a negative length\");\n"
	           "\tif ((uint64_t)n > SIZE_MAX / sizeof *s.ptr)\n"
	           "\t\tgxr_panic(line, \"slice too large\");\n"
	           "\ts.ptr = gxr_alloc((size_t)n * sizeof *s.ptr, line);\n"
	           "\tmemset(s.ptr, 0, (size_t)n * sizeof *s.ptr);\n"
	           "\ts.len = s.cap = (size_t)n;\n"
	           "\ts.a = gxr_pool_of(gxr_cur);\n"
	           "\treturn s;\n}\n", X, S, X);
	fprintf(o, "static inline %s *gxr_cptr_%s(%s s, int line)\n{\n"
	           "\tif (!s.len)\n"
	           "\t\tgxr_panic(line, \"cptr() of an empty slice\");\n"
	           "\treturn s.ptr;\n}\n", T, S, X);
	fprintf(o, "static inline %s gxr_mk_%s(size_t n, %s *v, int line)\n{\n"
	           "\t%s s = { NULL, 0, 0, NULL };\n"
	           "\ts.ptr = gxr_alloc(n * sizeof *v, line);\n"
	           "\tmemcpy(s.ptr, v, n * sizeof *v);\n"
	           "\ts.len = s.cap = n;\n"
	           "\ts.a = gxr_pool_of(gxr_cur);\n"
	           "\treturn s;\n}\n", X, S, T, X);
	/* lists (list[T], a pointer to a slice header): their storage is always push's (with gxr_used's word) */
	/* out of line: making a list isn't hot, and inlined it would bloat the loops around it */
	fprintf(o, "static GXR_NOINLINE %s *gxr_lmk_%s(size_t n, %s const *v, int line)\n{\n"
	           "\t%s *s = gxr_alloc(sizeof *s, line);\n"
	           "\t*s = (%s){ NULL, 0, 0, gxr_pool_of(gxr_cur) };\n"
	           "\tgxr_extend_%s(s, v, n, line, gxr_cur);\n"
	           "\treturn s;\n}\n", X, S, T, X, X, S);
	fprintf(o, "static inline %s *gxr_lfrom_%s(%s v, int line)\n{\n"
	           "\treturn gxr_lmk_%s(v.len, v.ptr, line);\n}\n", X, S, X, S);
	fprintf(o, "static inline void gxr_lclear_%s(%s *s, int line)\n{\n"
	           "\t(void)line;\n"
	           "\tif (s->ptr)\n\t\t*gxr_used(s->ptr) = 0;\n"
	           "\ts->len = 0;\n}\n", S, X);
	fprintf(o, "static inline %s gxr_ltake_%s(%s *s, int line)\n{\n"
	           "\t%s r = *s;\n"
	           "\t(void)line;\n"
	           "\ts->ptr = NULL;\n\ts->len = s->cap = 0;\n"
	           "\treturn r;\n}\n", X, S, X, X);
	fprintf(o, "static inline void gxr_linsert_%s(%s *s, int64_t i, %s v, struct gxr_arena *a, int line)\n{\n"
	           "\tif (i < 0 || (uint64_t)i > s->len)\n\t\tgxr_panic_idx(line, \"index\", (size_t)i, s->len);\n"
	           "\tgxr_push_in_%s(s, v, line, a);\n"
	           "\tmemmove(s->ptr + i + 1, s->ptr + i, (s->len - 1 - (size_t)i) * sizeof *s->ptr);\n"
	           "\ts->ptr[i] = v;\n}\n", S, X, T, S);
	if (t->elem->opt) { /* xs.get(i): ?T, none out of range */
		const struct type *ot = t->elem->opt;

		fputs("static inline ", o);
		emit_type(e, ot);
		fprintf(o, " gxr_sget_%s(%s s, int64_t i)\n{\n", S, X);
		if (is_bareopt(ot))
			fprintf(o, "\tif (i < 0 || (uint64_t)i >= s.len)\n\t\treturn %s;\n\treturn s.ptr[i];\n}\n", bare_none(ot));
		else
			fprintf(o, "\tif (i < 0 || (uint64_t)i >= s.len)\n\t\treturn (%s){ .ok = false };\n"
			           "\treturn (%s){ .ok = true, .val = s.ptr[i] };\n}\n", ot->cname, ot->cname);
	}
	if (t->elem->opt) { /* l.pop(): ?T */
		const struct type *ot = t->elem->opt;

		fputs("static inline ", o);
		emit_type(e, ot);
		fprintf(o, " gxr_lpop_%s(%s *s, int line)\n{\n\t(void)line;\n", S, X);
		if (is_bareopt(ot))
			fprintf(o, "\tif (!s->len)\n\t\treturn %s;\n", bare_none(ot));
		else
			fprintf(o, "\tif (!s->len)\n\t\treturn (%s){ .ok = false };\n", ot->cname);
		fputs("\ts->len--;\n\t*gxr_used(s->ptr) = s->len;\n", o);
		if (is_bareopt(ot))
			fputs("\treturn s->ptr[s->len];\n}\n", o);
		else
			fprintf(o, "\treturn (%s){ .ok = true, .val = s->ptr[s->len] };\n}\n", ot->cname);
	}
}

/* [a, b] -> gxr_mk_X(2, (T[2]){ a, b }, line); []T{} -> an empty header */
static void emit_alit_slice(struct emitter *e, const struct node *n, const struct type *t);

static void emit_alit(struct emitter *e, const struct node *n)
{
	FILE *o = e->o;
	int count;


	if (n->alit.list) { /* list[T]{...}: a new slice header, in the current arena with its storage */
		const struct type *st = n->ty->elem;
		const struct node *x;

		if (!n->alit.elems) {
			fprintf(o, "gxr_lmk_%s(0, NULL, %s)", slice_sfx(st), at(e, n->line));
			return;
		}
		fprintf(o, "gxr_lmk_%s(", slice_sfx(st));
		for (x = n->alit.elems, count = 0; x; x = x->next)
			count++;
		fprintf(o, "%d, (%s[%d]){ ", count, ctype(e, st->elem), count);
		for (x = n->alit.elems; x; x = x->next) {
			if (x != n->alit.elems)
				fputs(", ", o);
			emit_arg(e, x);
		}
		fprintf(o, " }, %s)", at(e, n->line));
		return;
	}
	emit_alit_slice(e, n, n->ty);
}

/* the slice of an array literal's elements, of type t */
static void emit_alit_slice(struct emitter *e, const struct node *n, const struct type *t)
{
	FILE *o = e->o;
	const struct node *x;
	int count = 0;

	for (x = n->alit.elems; x; x = x->next)
		count++;
	if (n->alit.rodata > 1) { /* static data (emit_rodata): a view of it, nothing allocated */
		fprintf(o, "((%s){ (%s *)gxl_%d_d, %d, %d, NULL })", t->cname, ctype(e, t->elem),
		        n->alit.rodata - 1, count, count);
		return;
	}
	if (!count) {
		fprintf(o, "(%s){ NULL, 0, 0, gxr_pool_of(gxr_cur) }", t->cname);
		return;
	}
	fprintf(o, "gxr_mk_%s(%d, (%s[%d]){ ", slice_sfx(t), count, ctype(e, t->elem), count);
	for (x = n->alit.elems; x; x = x->next) {
		if (x != n->alit.elems)
			fputs(", ", o);
		emit_arg(e, x);
	}
	fprintf(o, " }, %s)", at(e, n->line));
}

/* Literals of constants the checker found only read (alit.rodata): each
 * static data, gxl_N_d, as constant tables are; rodata becomes N + 1. */
static void rodata_walk(void *ctx, const struct node *n, const struct node *parent)
{
	struct emitter *e = ctx;

	(void)parent;
	if (n->kind == N_ALIT && n->alit.rodata == 1) {
		((struct node *)n)->alit.rodata = ++e->nrodata + 1;
		table_rows(e, n, strfmt(e, "gxl_%d", e->nrodata));
		return;
	}
	ast_each(n, rodata_walk, e);
}

static void emit_rodata(struct emitter *e, const struct node *root)
{
	const struct node *n;

	for (n = root->root.items; n; n = n->next)
		if (n->kind == N_FN && !n->fn.generic && n->fn.body)
			rodata_walk(e, n->fn.body, n);
}

/* map[K]V{k: v} -> gxr_mapnew_X(1, (K[1]){ k }, (V[1]){ v }, line) */
static void emit_mlit(struct emitter *e, const struct node *n)
{
	FILE *o = e->o;
	const struct node *x;
	int count = 0, pass;

	for (x = n->mlit.keys; x; x = x->next)
		count++;
	fprintf(o, "gxr_mapnew_%s(%d, ", map_sfx(n->ty), count);
	for (pass = 0; pass < 2; pass++) {
		if (!count) {
			fputs("NULL, ", o);
			continue;
		}
		fprintf(o, "(%s[%d]){ ", ctype(e, pass ? n->ty->elem : n->ty->key), count);
		for (x = pass ? n->mlit.vals : n->mlit.keys; x; x = x->next) {
			emit_arg(e, x);
			fputs(x->next ? ", " : "", o);
		}
		fputs(" }, ", o);
	}
	fprintf(o, "%s)", at(e, n->line));
}

/* Name{a: x, b: y} -> (gxs_Name){ .f_a = x, .f_b = y } */
static void emit_slit(struct emitter *e, const struct node *n)
{
	FILE *o = e->o;
	const struct node *init;

	fprintf(o, "(%s){ ", n->ty->cname);
	if (n->slit.variant)
		fprintf(o, ".tag = %s, .u = { .v_%s = { ", tag_of(e, n->ty, n->slit.variant), n->slit.variant);
	for (init = n->slit.inits; init; init = init->next) {
		if (init != n->slit.inits)
			fputs(", ", o);
		fprintf(o, ".f_%s = ", init->finit.name);
		emit_arg(e, init->finit.value);
	}
	fputs(n->slit.variant ? " } } }" : " }", o);
}

/* base.name where base is a C struct (or a pointer to one) */
static int is_cfield(const struct node *n)
{
	const struct type *t = n->field.base->ty;

	return t && (t->kind == TY_CNAME || (t->kind == TY_PTR && t->elem->kind == TY_CNAME));
}

static void emit_in(struct emitter *e, const struct node *n, int ctx)
{
	e->ctx = ctx;
	emit_expr(e, n);
}

/* &x as an argument or initializer; &*p is p, &s[i] the checked element pointer */
static void emit_addr(struct emitter *e, const struct node *x)
{
	if (x->kind == N_UNARY && x->unary.op == T_STAR) {
		emit_arg(e, x->unary.operand);
		return;
	}
	if (x->kind == N_INDEX && x->index.base->ty->kind == TY_SLICE) {
		fprintf(e->o, "gxr_at_%s(", slice_sfx(x->index.base->ty));
		emit_arg(e, x->index.base);
		fputs(", ", e->o);
		emit_ix(e, x->index.index);
		fprintf(e->o, ", %s)", at(e, x->line));
		return;
	}
	fputc('&', e->o);
	emit_expr(e, x);
}

/* an argument, initializer or right-hand side: anything but a comma */
static void emit_arg(struct emitter *e, const struct node *n)
{
	emit_in(e, n, P_ASSIGN);
}

static void emit_expr(struct emitter *e, const struct node *n)
{
	FILE *o = e->o;
	uint64_t v;
	int ctx = e->ctx, paren;

	e->ctx = P_POSTFIX;
	if (n->copy && !(n->kind == N_INDEX && n->index.base->ty->kind == TY_MAP)) {
		/* the end of a path read in place out of a map's storage, or a loop's
		 * entry: what it produces is copied into the current arena */
		struct node c = *n;

		c.copy = 0;
		fprintf(o, "%s(", own_fn(e, n->ty));
		emit_arg(e, &c);
		fprintf(o, ", %s)", at(e, n->line));
		return;
	}
	switch (n->kind) {
	case N_INT:
		if (n->ty == &ty_decimal) {
			emit_dec_lit(e, n, 0);
			return;
		}
		int_lit_value(n->raw.text, &v);
		emit_int_value(e, n->ty, v, 0, hex_text(e, n->raw.text), ctx);
		return;
	case N_CHAR:
		emit_char_value(e, n->ty, char_lit_value(n->raw.text), ctx);
		return;
	case N_FLOAT:
		if (n->ty == &ty_decimal) {
			emit_dec_lit(e, n, 0);
			return;
		}
		if (n->ty->bits == 64) {
			fputs(n->raw.text, o);
			return;
		}
		paren = open_prec(e, P_UNARY, ctx);
		fprintf(o, "(float)%s", n->raw.text); /* rounded as double first, like the checker */
		close_prec(e, paren);
		return;
	case N_BOOL:
		fputs(n->bool_.value ? "true" : "false", o);
		return;
	case N_STR:
		emit_str(e, n);
		return;
	case N_IDENT:
		emit_name(e, n);
		return;
	case N_UNARY:
		emit_unary(e, n, ctx);
		return;
	case N_BINARY:
		emit_binary(e, n->bin.op, n->bin.lhs, n->bin.rhs, n->line, ctx);
		return;
	case N_CALL:
		emit_call(e, n, ctx);
		return;
	case N_INTERP:
		emit_interp(e, n);
		return;
	case N_FMT:
		emit_fmt(e, n);
		return;
	case N_NONE:
		fputs(n->ty && n->ty->kind == TY_OPTION && n->ty->elem->kind == TY_ID ? "0" : "NULL", o);
		return;
	case N_INDEX:
		/* a string's byte, else *gxr_at_X(...) or *gxr_mapat_X(...): the
		 * element in place; copy on a map: a read, copied out of it */
		paren = n->index.base->ty == &ty_string || (n->index.base->ty->kind == TY_MAP && n->copy) ? 0 :
		        open_prec(e, P_UNARY, ctx);
		if (n->index.base->ty->kind == TY_MAP)
			fprintf(o, n->copy ? "gxr_mapread_%s(" : "*gxr_mapat_%s(", map_sfx(n->index.base->ty));
		else if (n->index.base->ty == &ty_string)
			fputs("gxr_str_at(", o);
		else
			fprintf(o, "*gxr_at_%s(", slice_sfx(n->index.base->ty));
		emit_arg(e, n->index.base);
		fputs(", ", o);
		if (n->index.base->ty->kind == TY_MAP)
			emit_arg(e, n->index.index);
		else
			emit_ix(e, n->index.index);
		fprintf(o, ", %s)", at(e, n->line));
		close_prec(e, paren);
		return;
	case N_SLICE:
		emit_slice(e, n);
		return;
	case N_FIELD:
		if (n->field.base->sym && n->field.base->sym->kind == SYM_TYPE) { /* Enum.Variant */
			fprintf(o, "(%s){ .tag = %s }", n->ty->cname, tag_at(e, n->ty, n->aux));
			return;
		}
		/* C.f as a C callback type, const C.NAME T: (T)(NAME) (a macro, perhaps);
		 * the struct C. declaration is the claim for a C field: cast to it
		 * (but a C struct by value can't be cast) */
		if ((n->sym && (n->sym->kind == SYM_CFN || n->sym->kind == SYM_CCONST)) ||
		    (is_cfield(n) && n->ty->kind != TY_CNAME)) {
			paren = open_prec(e, P_UNARY, ctx);
			fputc('(', o);
			emit_type(e, n->ty);
			fputc(')', o);
			if (n->sym && (n->sym->kind == SYM_CFN || n->sym->kind == SYM_CCONST)) {
				fprintf(o, "(%s)", n->field.name);
			} else {
				emit_expr(e, n->field.base);
				fprintf(o, "%s%s", n->field.base->ty->kind == TY_PTR ? "->" : ".", n->field.name);
			}
			close_prec(e, paren);
			return;
		}
		if (!is_cfield(n) && (n->field.base->ty->kind == TY_MAP || n->field.base->ty->kind == TY_CHAN ||
		                      n->field.base->ty == &ty_string || n->field.base->ty->kind == TY_SLICE)) {
			/* .len: a size_t in C, an int in G */
			paren = open_prec(e, P_UNARY, ctx);
			fputs("(int64_t)", o);
			emit_in(e, n->field.base, P_POSTFIX);
			fputs(n->field.base->ty->kind == TY_MAP ? "->live" : n->field.base->ty->kind == TY_CHAN ? "->n" : ".len", o);
			close_prec(e, paren);
			return;
		}
		emit_expr(e, n->field.base);
		if (is_cfield(n))
			fprintf(o, "%s%s", n->field.base->ty->kind == TY_PTR ? "->" : ".", n->field.name);
		else
			fprintf(o, "%sf_%s", n->field.base->ty->kind == TY_PTR ? "->" : ".", n->field.name);
		return;
	case N_SLIT:
		emit_slit(e, n);
		return;
	case N_ALIT:
		emit_alit(e, n);
		return;
	case N_MLIT:
		emit_mlit(e, n);
		return;
	case N_PCAST: /* &T(p), ?&T(p) from &void, or any pointer as &void */
		if (n->ty->kind == TY_IFACE && n->unary.operand->ty->kind != TY_PTR) { /* a small T, copied in */
			fprintf(o, "gxv_mk_%s(", iface_table_(e, n->unary.operand->ty, n->ty, 1) + 4);
			emit_arg(e, n->unary.operand);
			fputc(')', o);
			return;
		}
		if (n->ty->kind == TY_IFACE) { /* &T as interface I: the pointer and T's table for I */
			fprintf(o, "((%s){ .d = { .p = (void *)", n->ty->cname);
			emit_in(e, n->unary.operand, P_UNARY);
			fprintf(o, " }, .vt = &%s })", iface_table(e, n->unary.operand->ty->elem, n->ty));
			return;
		}
		paren = open_prec(e, P_UNARY, ctx);
		fputc('(', o);
		emit_type(e, n->ty);
		fputc(')', o);
		emit_in(e, n->unary.operand, P_UNARY);
		close_prec(e, paren);
		return;
	case N_WRAP: /* T or none as a ?T value */
		if (is_bareopt(n->ty)) { /* ?id[T]: the handle itself, or 0 */
			if (n->unary.operand->kind == N_NONE)
				fputs(bare_none(n->ty), o);
			else
				emit_in(e, n->unary.operand, ctx);
			return;
		}
		if (n->unary.operand->kind == N_NONE) {
			fprintf(o, "(%s){ .ok = false }", n->ty->cname);
		} else {
			fprintf(o, "(%s){ .ok = true, .val = ", n->ty->cname);
			emit_arg(e, n->unary.operand);
			fputs(" }", o);
		}
		return;
	case N_COND:
		paren = open_prec(e, P_COND, ctx);
		emit_in(e, n->if_.cond, P_LOR);
		fputs(" ? ", o);
		emit_in(e, n->if_.then, P_LOR);
		fputs(" : ", o);
		emit_in(e, n->if_.els, P_COND);
		close_prec(e, paren);
		return;
	default:
		break;
	}
	die("emit: unexpected expression at %d:%d", n->line, n->col);
}

/* ---- evaluation order: hoist operands into temporaries ----
 *
 * G evaluates operands, arguments and interpolation parts left to right;
 * C leaves most of that unspecified. Within each group of operands C may
 * reorder, we hoist into `T const gxt_N = ...;` every operand whose position
 * matters, in source order, before the statement that uses it.
 *
 * pure:   evaluation has no effects (no calls, nothing that panics or
 *         allocates); it may read mutable state.
 * stable: pure and independent of mutable state. Only `mut` bindings can
 *         change mid-statement (only they can have their address taken), so
 *         literals, immutable bindings, temporaries and addresses are stable. */

#define KIDS_MAX 32

static int is_logic(const struct node *n)
{
	return n->kind == N_BINARY && (n->bin.op == T_ANDAND || n->bin.op == T_OROR);
}

static int is_cond(const struct node *n)
{
	return n->kind == N_COND;
}

static int is_arith(enum tok_kind op)
{
	return op == T_PLUS || op == T_MINUS || op == T_STAR || op == T_SLASH;
}

static int pure(const struct node *n)
{
	const struct sym *y;

	switch (n->kind) {
	case N_INT: case N_FLOAT: case N_CHAR: case N_BOOL: case N_STR: case N_IDENT: case N_NONE:
		return 1;
	case N_WRAP:
	case N_PCAST:
		return pure(n->unary.operand);
	case N_UNARY:
		if (n->unary.op == T_AMP && (n->unary.operand->kind == N_SLIT ||
		                             (n->unary.operand->kind == N_FIELD && !n->unary.operand->field.base->ty)))
			return 0; /* allocates */
		if (n->unary.op == T_MINUS && n->ty->kind == TY_INT && n->unary.operand->kind != N_INT)
			return 0; /* -MIN panics */
		return pure(n->unary.operand);
	case N_BINARY:
		if (n->bin.lhs->ty == &ty_decimal && is_arith(n->bin.op))
			return 0; /* may panic (overflow, division by zero) */
		switch (n->bin.op) {
		case T_SLASH:
		case T_PERCENT:
			if (n->bin.lhs->ty->kind == TY_INT)
				return 0; /* may panic */
			break;
		case T_SHL:
		case T_SHR:
			if (!const_shift(n->bin.rhs, n->bin.lhs->ty))
				return 0; /* may panic */
			break;
		case T_PLUS:
			if (n->bin.lhs->ty == &ty_string)
				return 0; /* allocates */
			/* fallthrough */
		case T_MINUS:
		case T_STAR:
			if (n->bin.lhs->ty->kind == TY_INT)
				return 0; /* may panic (overflow) */
			break;
		default:
			break;
		}
		return pure(n->bin.lhs) && pure(n->bin.rhs);
	case N_CALL:
		y = n->call.callee->sym;
		if (!y || y->kind != SYM_TYPE)
			return 0; /* calls and methods */
		if (n->ty == &ty_string)
			return 0; /* string(p): reads C memory, NULL panics */
		if (n->ty->kind == TY_INT && n->call.args->ty->kind == TY_FLOAT)
			return 0; /* checked float -> int may panic */
		if (checked_conv(n))
			return 0; /* an integer that may not fit panics */
		return pure(n->call.args);
	case N_FIELD:
		return pure(n->field.base);
	case N_SLIT: {
		const struct node *i;

		for (i = n->slit.inits; i; i = i->next)
			if (!pure(i->finit.value))
				return 0;
		return 1;
	}
	case N_COND:
		return pure(n->if_.cond) && pure(n->if_.then) && pure(n->if_.els);
	default:
		return 0; /* INDEX SLICE INTERP: may panic or allocate */
	}
}

/* &x never changes, nor &x.f for a struct x; anything through a pointer or
 * into a slice can (receivers of &T methods take such addresses). */
static int stable_addr(const struct node *n)
{
	if (n->kind == N_IDENT)
		return 1;
	if (n->kind == N_FIELD && n->field.base->ty && n->field.base->ty->kind != TY_PTR)
		return stable_addr(n->field.base);
	return 0; /* also &E.V: a fresh allocation each time */
}

static int stable(const struct node *n)
{
	switch (n->kind) {
	case N_INT: case N_FLOAT: case N_CHAR: case N_BOOL: case N_STR: case N_NONE:
		return 1;
	case N_IDENT: /* a mut binding never changed itself, nor its address taken, can't change either */
		return !n->sym || !n->sym->is_mut ||
		       (n->sym->kind == SYM_VAR && !n->sym->modified && !n->sym->addr_taken && !n->sym->amp_taken);
	case N_WRAP:
	case N_PCAST:
		return stable(n->unary.operand);
	case N_UNARY:
		if (n->unary.op == T_AMP)
			return stable_addr(n->unary.operand);
		if (n->unary.op == T_STAR)
			return 0; /* the memory may change */
		return pure(n) && stable(n->unary.operand); /* -MIN panics */
	case N_BINARY:
		return pure(n) && stable(n->bin.lhs) && stable(n->bin.rhs);
	case N_CALL:
		return pure(n) && stable(n->call.args);
	case N_FIELD:
		if ((n->sym && n->sym->kind == SYM_CCONST) || !n->field.base->ty)
			return 1; /* a C constant or Enum.Variant: no memory, no operands */
		return n->field.base->ty->kind != TY_PTR && stable(n->field.base); /* memory behind a pointer may change */
	case N_SLIT: {
		const struct node *i;

		for (i = n->slit.inits; i; i = i->next)
			if (!stable(i->finit.value))
				return 0;
		return 1;
	}
	case N_COND:
		return pure(n) && stable(n->if_.cond) && stable(n->if_.then) && stable(n->if_.els);
	default:
		return 0;
	}
}

/* The operands of n whose relative order C leaves unspecified. With out NULL, only counts. */
static int collect(struct node *n, struct node **out)
{
	struct node *a;
	int k = 0;

#define ADD(x) do { if (out) out[k] = (x); k++; } while (0)
	switch (n->kind) {
	case N_UNARY:
	case N_WRAP:
	case N_PCAST:
		ADD(n->unary.operand);
		break;
	case N_BINARY:
		ADD(n->bin.lhs);
		ADD(n->bin.rhs);
		break;
	case N_CALL:
		if (n->call.callee->kind == N_FIELD && n->call.callee->field.base->ty &&
		    n->call.callee->field.base->ty->kind == TY_IFACE)
			ADD(n->call.callee->field.base); /* through an interface: the value, before the arguments */
		else if (n->call.callee->ty && n->call.callee->ty->kind == TY_FN)
			ADD(n->call.callee); /* a function value: before the arguments */
		else if (n->call.callee->kind == N_FIELD && (!n->call.callee->sym || is_method(n->call.callee)) &&
		         !(n->call.callee->field.base->kind == N_ALIT && n->call.callee->field.base->alit.bare))
			ADD(n->call.callee->field.base); /* method receiver ([]T in []T.zero(n) is a type) */
		for (a = n->call.args; a; a = a->next)
			ADD(a);
		break;
	case N_INTERP:
		for (a = n->interp.parts; a; a = a->next)
			ADD(a);
		break;
	case N_FMT:
		ADD(n->fmt.expr);
		break;
	case N_INDEX:
		ADD(n->index.base);
		ADD(n->index.index);
		break;
	case N_SLICE:
		ADD(n->slice.base);
		if (n->slice.lo)
			ADD(n->slice.lo);
		if (n->slice.hi)
			ADD(n->slice.hi);
		break;
	case N_FIELD:
		if (!(n->sym && n->sym->kind == SYM_CCONST) && n->field.base->ty) /* C.NAME, Enum.V: no operand */
			ADD(n->field.base);
		break;
	case N_SLIT:
		for (a = n->slit.inits; a; a = a->next)
			ADD(a->finit.value);
		break;
	case N_ALIT:
		for (a = n->alit.elems; a; a = a->next)
			ADD(a);
		break;
	case N_MLIT: { /* k1, v1, k2, v2, ...: source order */
		struct node *v = n->mlit.vals;

		for (a = n->mlit.keys; a && v; a = a->next, v = v->next) {
			ADD(a);
			ADD(v);
		}
		break;
	}
	default:
		break;
	}
#undef ADD
	return k;
}

static struct node **kids(struct emitter *e, struct node *n, struct node **buf, int *cnt)
{
	struct node **k = buf;

	*cnt = collect(n, NULL);
	if (*cnt > KIDS_MAX)
		k = arena_alloc(e->a, (size_t)*cnt * sizeof *k);
	collect(n, k);
	return k;
}

/* Hoist every non-stable operand before the last effectful one, and that
 * one too if a non-stable operand follows it. */
static void plan(struct node **k, int cnt, int *last, int *later)
{
	int i;

	*last = -1;
	*later = 0;
	for (i = 0; i < cnt; i++)
		if (!pure(k[i]))
			*last = i;
	for (i = *last + 1; i < cnt; i++)
		if (!stable(k[i]))
			*later = 1;
}

static int must_hoist(const struct node *x, int i, int last, int later)
{
	return !stable(x) && (i < last || (i == last && later));
}

static int needs_hoist(struct emitter *e, struct node *n)
{
	struct node *buf[KIDS_MAX], **k;
	int cnt, i, last, later;

	if (is_logic(n))
		return needs_hoist(e, n->bin.lhs) || needs_hoist(e, n->bin.rhs);
	if (is_cond(n)) /* a branch that leaves is a statement: lowered to an if */
		return leaves(n->if_.then) || leaves(n->if_.els) || needs_hoist(e, n->if_.cond) ||
		       needs_hoist(e, n->if_.then) || needs_hoist(e, n->if_.els);
	if (n->kind == N_PROP || n->kind == N_OR || n->kind == N_MATCH)
		return 1;
	k = kids(e, n, buf, &cnt);
	plan(k, cnt, &last, &later);
	for (i = 0; i < cnt; i++)
		if (must_hoist(k[i], i, last, later) || needs_hoist(e, k[i]))
			return 1;
	return 0;
}

static const char *tmpname(struct emitter *e)
{
	char buf[32];
	int n = snprintf(buf, sizeof buf, "gxt_%d", e->tmp++);

	return arena_strndup(e->a, buf, (size_t)n);
}

/* Turns n into a reference to a temporary, in place (keeps ty and next). */
static void become_ref(struct node *n, const char *name)
{
	n->kind = N_IDENT;
	n->ident.name = name;
	n->sym = NULL;
	n->copy = 0; /* a temporary holds the value as made (copied, if it was) */
}

static void hoist(struct emitter *e, struct node *n)
{
	const char *name;

	if (n->kind == N_IDENT && !n->sym)
		return; /* already a temporary */
	name = tmpname(e);
	indent(e);
	emit_type(e, n->ty);
	fprintf(e->o, " const %s = ", name);
	emit_arg(e, n);
	fputs(";\n", e->o);
	become_ref(n, name);
}

static void prep(struct emitter *e, struct node *n);

static const char *member(struct emitter *e, const char *name, const char *field)
{
	size_t a = strlen(name), b = strlen(field);
	char *s = arena_alloc(e->a, a + b + 2);

	memcpy(s, name, a);
	s[a] = '.';
	memcpy(s + a + 1, field, b + 1);
	return s;
}

/* The early return of a failure, in the enclosing function's own type;
 * err is the C expression for the message (results only). */
static void emit_fail(struct emitter *e, const char *err)
{
	if (e->ret->kind == TY_RESULT)
		fprintf(e->o, "return (%s){ .ok = false, .err = %s };\n", e->ret->cname, err);
	else if (is_bareopt(e->ret))
		fprintf(e->o, "return %s;\n", bare_none(e->ret));
	else
		fprintf(e->o, "return (%s){ .ok = false };\n", e->ret->cname);
}

/* Evaluates a !T/?T value into a temporary; returns its name. */
static const char *wrapped_tmp(struct emitter *e, struct node *x)
{
	const char *name;

	prep(e, x);
	name = tmpname(e);
	indent(e);
	emit_type(e, x->ty);
	fprintf(e->o, " const %s = ", name);
	emit_arg(e, x);
	fputs(";\n", e->o);
	return name;
}

/* x?  ->  W const t = x; if (!t.ok) return <failure>;   value: t.val
 * (for ?&T the temporary is the pointer itself: test and value are t).
 * A message crossing pools on its way out is copied first. */
static void lower_prop(struct emitter *e, struct node *n)
{
	int plain = is_bareopt(n->unary.operand->ty);
	const char *t = wrapped_tmp(e, n->unary.operand), *err = NULL;

	indent(e);
	fprintf(e->o, "if (!%s%s) {\n", t, plain ? "" : ".ok");
	e->depth++;
	if (e->ret->kind == TY_RESULT) {
		err = member(e, t, "err");
		if (crosses_pool(e))
			err = copy_err_out(e, err, n->line);
	}
	run_defers(e, 0); /* leaving the function */
	indent(e);
	emit_fail(e, err);
	e->depth--;
	indent(e);
	fputs("}\n", e->o);
	become_ref(n, plain ? t : member(e, t, "val"));
}

/* x or { ... }  ->
 *     W const a = x;
 *     T b = a.val;                      (only if the value is used)
 *     if (!a.ok) {
 *         gxs_Error const v_err = a.err;  (!T only, if the block uses it)
 *         ...block...
 *         b = <value>;                  (if the block gives one)
 *         ...the block's defers...
 *     }
 * and the expression becomes b. Failures carry a zero val (designated
 * initializers), so the initial copy is always defined. For ?&T, a is the
 * pointer: the test is !a and b starts as a. */
static void lower_or(struct emitter *e, struct node *n, int use_value)
{
	FILE *o = e->o;
	struct node *s;
	int plain = is_bareopt(n->or_.expr->ty);
	const char *a = wrapped_tmp(e, n->or_.expr), *b = NULL;

	if (use_value && n->ty != &ty_void) {
		b = tmpname(e);
		indent(e);
		emit_type(e, n->ty);
		if (n->aux == 1 && !is_bareopt(n->ty)) /* widened to ?T: success is some(val) */
			fprintf(o, " %s = (%s){ .ok = true, .val = %s%s };\n", b, n->ty->cname, a, plain ? "" : ".val");
		else
			fprintf(o, " %s = %s%s;\n", b, a, plain ? "" : ".val");
	}
	indent(e);
	fprintf(o, "if (!%s%s) {\n", a, plain ? "" : ".ok");
	e->depth++;
	push_frame(e, 0);
	if (n->sym && n->sym->reads > 0) {
		indent(e);
		fprintf(o, "gxs_Error const v_%s = %s.err;\n", n->sym->name, a);
	}
	for (s = n->or_.block->block.stmts; s; s = s->next) {
		if (s != n->or_.value) {
			emit_stmt(e, s);
			continue;
		}
		line_dir(e, s->line);
		prep(e, s);
		indent(e);
		if (b)
			fprintf(o, "%s = ", b);
		else
			fputs("(void)", o);
		emit_in(e, s, P_UNARY);
		fputs(";\n", o);
	}
	pop_frame(e);
	e->depth--;
	indent(e);
	fputs("}\n", o);
	become_ref(n, b ? b : a);
}

/* a && b with hoists inside b: keep short-circuiting by lowering to an if. */
static void lower_logic(struct emitter *e, struct node *n)
{
	FILE *o = e->o;
	const char *name = tmpname(e);

	indent(e);
	fprintf(o, "bool %s = ", name);
	emit_arg(e, n->bin.lhs);
	fputs(";\n", o);
	indent(e);
	fprintf(o, "if (%s%s) {\n", n->bin.op == T_OROR ? "!" : "", name);
	e->depth++;
	prep(e, n->bin.rhs);
	indent(e);
	fprintf(o, "%s = ", name);
	emit_arg(e, n->bin.rhs);
	fputs(";\n", o);
	e->depth--;
	indent(e);
	fputs("}\n", o);
	become_ref(n, name);
}

/* if c { a } else { b } with hoists in a branch: only the chosen branch's run. */
static void lower_cond(struct emitter *e, struct node *n)
{
	FILE *o = e->o;
	const char *name = tmpname(e);
	int k;

	indent(e);
	emit_type(e, n->ty);
	fprintf(o, " %s;\n", name);
	indent(e);
	fputs("if (", o);
	emit_arg(e, n->if_.cond);
	fputs(") {\n", o);
	for (k = 0; k < 2; k++) {
		struct node *x = k ? n->if_.els : n->if_.then;

		e->depth++;
		if (leaves(x)) { /* return, break, continue, panic, exit: no value */
			emit_stmt(e, x);
		} else {
			prep(e, x);
			indent(e);
			fprintf(o, "%s = ", name);
			emit_arg(e, x);
			fputs(";\n", o);
		}
		e->depth--;
		indent(e);
		fputs(k ? "}\n" : "} else {\n", o);
	}
	become_ref(n, name);
}

static void lower_group(struct emitter *e, struct node *n);
static void lower_select(struct emitter *e, struct node *n);

/* Emits the hoists n needs (n itself is never hoisted here). */
static void emit_match(struct emitter *e, struct node *n);

/* match as an expression: a temporary, set in each arm by the statement's
 * code (switch or if chain), which only the chosen arm runs */
static void lower_match(struct emitter *e, struct node *n)
{
	const char *name = tmpname(e);
	struct node *m = node_new(e->a, N_MATCH, n->line, n->col), *arm, **tail = &m->match.arms;

	indent(e);
	emit_type(e, n->ty);
	fprintf(e->o, " %s = { 0 }; /* every arm sets it */\n", name);
	m->match.expr = n->match.expr;
	for (arm = n->match.arms; arm; arm = arm->next) {
		struct node *a = node_new(e->a, N_ARM, arm->line, arm->col), *set, *dst;

		*a = *arm;
		a->next = NULL;
		dst = node_new(e->a, N_IDENT, arm->line, arm->col);
		dst->ident.name = name;
		dst->ty = n->ty;
		set = node_new(e->a, N_ASSIGN, arm->arm.body->line, arm->arm.body->col);
		set->bin.op = T_ASSIGN;
		set->bin.lhs = dst;
		set->bin.rhs = arm->arm.body;
		set->ty = n->ty;
		if (leaves(arm->arm.body)) /* return, break, continue, panic, exit: the arm is that statement */
			set = arm->arm.body;
		a->arm.body = node_new(e->a, N_BLOCK, arm->line, arm->col);
		a->arm.body->block.stmts = set;
		*tail = a;
		tail = &a->next;
	}
	emit_match(e, m);
	become_ref(n, name);
}

static void prep(struct emitter *e, struct node *n)
{
	struct node *buf[KIDS_MAX], **k;
	int cnt, i, last, later;

	if (n->kind == N_MATCH) {
		lower_match(e, n);
		return;
	}
	if (n->kind == N_GROUP) { /* taskgroup { } or { }, taskgroup { }? */
		lower_group(e, n);
		return;
	}
	if (n->kind == N_SELECT) { /* select { } or { }, select { }? */
		lower_select(e, n);
		return;
	}
	if (n->sel) /* its operands were evaluated by its select */
		return;
	if (n->kind == N_PROP) {
		lower_prop(e, n);
		return;
	}
	if (n->kind == N_OR) {
		lower_or(e, n, 1);
		return;
	}
	if (is_logic(n)) {
		prep(e, n->bin.lhs);
		if (needs_hoist(e, n->bin.rhs))
			lower_logic(e, n);
		return;
	}
	if (is_cond(n)) {
		prep(e, n->if_.cond);
		if (leaves(n->if_.then) || leaves(n->if_.els) || needs_hoist(e, n->if_.then) || needs_hoist(e, n->if_.els))
			lower_cond(e, n);
		return;
	}
	k = kids(e, n, buf, &cnt);
	plan(k, cnt, &last, &later);
	for (i = 0; i < cnt; i++) {
		int h = must_hoist(k[i], i, last, later); /* decide before prep rewrites it */

		prep(e, k[i]);
		if (h)
			hoist(e, k[i]);
	}
}

/* print, println, eprint or eprintln of an interpolation */
static int is_print_interp(const struct node *n)
{
	const struct sym *y = n->call.callee->sym;

	return y && y->kind == SYM_BUILTIN && strstr(y->name, "print") && n->call.args &&
	       n->call.args->kind == N_INTERP;
}

/* println("a${f(x)}b"): what the parts compute stays where it is made, but the
 * text, and the line joined from it, live in the scratch arena until the next
 * print, so printing in a loop doesn't grow the caller's arena. Only the
 * runtime's formatting runs inside it. */
static void emit_print_interp(struct emitter *e, struct node *n)
{
	struct node *p, *x;
	int i, last = -1;

	for (i = 0, p = n->call.args->interp.parts; p; p = p->next, i++)
		if (!pure(p->kind == N_FMT ? p->fmt.expr : p))
			last = i;
	for (i = 0, p = n->call.args->interp.parts; p; p = p->next, i++) { /* left to right, as prep would */
		x = p->kind == N_FMT ? p->fmt.expr : p;
		prep(e, x);
		if (!pure(x) || (i < last && !stable(x)))
			hoist(e, x);
	}
	indent(e);
	fputs("gxr_scratch_enter();\n", e->o);
	indent(e);
	emit_in(e, n, P_UNARY);
	fputs(";\n", e->o);
	indent(e);
	fputs("gxr_scratch_leave();\n", e->o);
}

/* assert(cond, msg): the message is made only when cond fails. assert_eq(got,
 * want): each evaluated once, left to right; on failure both are formatted
 * (in the scratch arena: the program is about to stop anyway). */
static void emit_assert(struct emitter *e, struct node *n)
{
	FILE *o = e->o;
	struct node *a = n->call.args, *b = a->next, *eq;

	if (strcmp(n->call.callee->sym->name, "assert") == 0) {
		prep(e, a);
		indent(e);
		fputs("if (!(", o);
		emit_arg(e, a);
		fputs(")) {\n", o);
		e->depth++;
		if (b)
			prep(e, b);
		indent(e);
		fputs("gxr_assert_fail(", o);
		if (b)
			emit_arg(e, b);
		else
			fputs("(gxr_str){ \"\", 0 }", o);
		fprintf(o, ", %s);\n", at(e, n->line));
		e->depth--;
		indent(e);
		fputs("}\n", o);
		return;
	}
	prep(e, a);
	if (!stable(a))
		hoist(e, a);
	prep(e, b);
	if (!pure(b))
		hoist(e, b);
	eq = node_new(e->a, N_BINARY, n->line, n->col);
	eq->bin.op = T_EQ;
	eq->bin.lhs = a;
	eq->bin.rhs = b;
	eq->ty = &ty_bool;
	indent(e);
	fputs("if (!(", o);
	emit_arg(e, eq);
	fputs(")) {\n", o);
	e->depth++;
	indent(e);
	fputs("gxr_scratch_enter();\n", o);
	indent(e);
	fputs("gxr_assert_eq_fail(", o);
	emit_as_str(e, a);
	fputs(", ", o);
	emit_as_str(e, b);
	fprintf(o, ", %d, %s);\n", a->ty == &ty_string, at(e, n->line));
	e->depth--;
	indent(e);
	fputs("}\n", o);
}

/* ---- statements ---- */

/* defer is block-scoped (Zig): every G block is a frame, and `defer`
 * records its statement in the innermost one. Leaving a frame runs its
 * deferred statements newest first: at the end of the block, and on every
 * return, break, continue, `?` or or-block exit that crosses it. Each run
 * emits a fresh copy of the statement, because lowering rewrites the tree. */

struct dnode {
	struct node *stmt;
	struct dnode *next; /* older defers */
};

struct dframe {
	struct dframe *up;
	struct dnode *defers; /* newest first */
	int loop;             /* a loop body: where break/continue stop */
	int pool;             /* a pool block: leaving it frees its arena */
	const char *arena;    /* a pool block: its arena variable */
	const char *group;    /* a group block: its variable (leaving it first waits for its tasks) */
	int gline;            /* a group block: its line */
};

static struct node *clone(struct emitter *e, const struct node *n);

static struct node *clone_list(struct emitter *e, const struct node *n)
{
	struct node *head = NULL, **tail = &head;

	for (; n; n = n->next) {
		*tail = clone(e, n);
		tail = &(*tail)->next;
	}
	return head;
}

static struct node *clone(struct emitter *e, const struct node *n)
{
	const struct node *s;
	struct node *c, *t;

	if (!n)
		return NULL;
	c = ARENA_NEW(e->a, struct node);
	*c = *n;
	c->next = NULL;
	switch (n->kind) {
	case N_BLOCK:
		c->block.stmts = clone_list(e, n->block.stmts);
		break;
	case N_LET:
		c->let.value = clone(e, n->let.value);
		break;
	case N_ASSIGN:
	case N_BINARY:
		c->bin.lhs = clone(e, n->bin.lhs);
		c->bin.rhs = clone(e, n->bin.rhs);
		break;
	case N_INCDEC:
	case N_UNARY:
	case N_PROP:
	case N_WRAP:
	case N_PCAST:
		c->unary.operand = clone(e, n->unary.operand);
		break;
	case N_IF:
		c->if_.cond = clone(e, n->if_.cond);
		c->if_.then = clone(e, n->if_.then);
		c->if_.els = clone(e, n->if_.els);
		break;
	case N_FOR:
		c->for_.cond = clone(e, n->for_.cond);
		c->for_.lo = clone(e, n->for_.lo);
		c->for_.hi = clone(e, n->for_.hi);
		c->for_.body = clone(e, n->for_.body);
		c->for_.coll = clone(e, n->for_.coll);
		break;
	case N_RETURN:
		c->return_.value = clone(e, n->return_.value);
		break;
	case N_POOL:
	case N_GROUP:
		c->pool_.body = clone(e, n->pool_.body);
		break;
	case N_SPAWN:
		c->defer_.body = clone(e, n->defer_.body);
		break;
	case N_MATCH:
	case N_SELECT:
		c->match.expr = clone(e, n->match.expr);
		c->match.arms = clone_list(e, n->match.arms);
		break;
	case N_ARM:
		c->arm.pats = clone_list(e, n->arm.pats);
		c->arm.body = clone(e, n->arm.body);
		break;
	case N_DEFER:
		c->defer_.body = clone(e, n->defer_.body);
		break;
	case N_CALL:
		c->call.callee = clone(e, n->call.callee);
		c->call.args = clone_list(e, n->call.args);
		break;
	case N_INDEX:
		c->index.base = clone(e, n->index.base);
		c->index.index = clone(e, n->index.index);
		break;
	case N_SLICE:
		c->slice.base = clone(e, n->slice.base);
		c->slice.lo = clone(e, n->slice.lo);
		c->slice.hi = clone(e, n->slice.hi);
		break;
	case N_FIELD:
		c->field.base = clone(e, n->field.base);
		break;
	case N_INTERP:
		c->interp.parts = clone_list(e, n->interp.parts);
		break;
	case N_FMT:
		c->fmt.expr = clone(e, n->fmt.expr);
		break;
	case N_COND:
		c->if_.cond = clone(e, n->if_.cond);
		c->if_.then = clone(e, n->if_.then);
		c->if_.els = clone(e, n->if_.els);
		break;
	case N_FINIT:
		c->finit.value = clone(e, n->finit.value);
		break;
	case N_SLIT:
		c->slit.inits = clone_list(e, n->slit.inits);
		break;
	case N_ALIT:
		c->alit.elems = clone_list(e, n->alit.elems);
		break;
	case N_MLIT:
		c->mlit.keys = clone_list(e, n->mlit.keys);
		c->mlit.vals = clone_list(e, n->mlit.vals);
		break;
	case N_OR:
		c->or_.expr = clone(e, n->or_.expr);
		c->or_.block = clone(e, n->or_.block);
		c->or_.value = NULL;
		for (s = n->or_.block->block.stmts, t = c->or_.block->block.stmts; s; s = s->next, t = t->next)
			if (s == n->or_.value)
				c->or_.value = t;
		break;
	default:
		break; /* leaves and type nodes: nothing below them changes */
	}
	return c;
}

static void push_frame(struct emitter *e, int loop)
{
	struct dframe *f = ARENA_NEW(e->a, struct dframe);

	f->up = e->frames;
	f->loop = loop;
	e->frames = f;
}

/* early: a jump (return, break, continue, ?) leaves the frame, so a
 * taskgroup is cancelled before it is waited for */
static void run_frame(struct emitter *e, const struct dframe *f, int early)
{
	const struct dnode *d;

	if (f->group) {
		if (early) {
			indent(e);
			fprintf(e->o, "gxr_group_cancel(&%s);\n", f->group);
		}
		indent(e);
		fprintf(e->o, "gxr_group_wait(&%s, %s);\n", f->group, at(e, f->gline));
		indent(e);
		fprintf(e->o, "gxr_group_close(&%s);\n", f->group);
	}
	for (d = f->defers; d; d = d->next)
		emit_stmt(e, clone(e, d->stmt));
}

/* Falling off the end of the innermost block: run its defers, leave it. */
static void pop_frame(struct emitter *e)
{
	run_frame(e, e->frames, 0);
	e->frames = e->frames->up;
}

/* Is there deferred code a jump would cross? All frames for return and ?,
 * up to the innermost loop body for break and continue. */
static int pending(const struct emitter *e, int to_loop)
{
	const struct dframe *f;

	for (f = e->frames; f; f = f->up) {
		if (f->defers || f->group)
			return 1;
		if (to_loop && f->loop)
			break;
	}
	return 0;
}

static void run_defers(struct emitter *e, int to_loop)
{
	const struct dframe *f;

	for (f = e->frames; f; f = f->up) {
		run_frame(e, f, 1);
		if (to_loop && f->loop)
			break;
	}
}

/* taskgroup { }: err, the gxs_Error its first failure goes to, and failed,
 * an int set from the group once it has ended (both NULL: its tasks can't
 * fail). Left by any path, it is waited for (and cancelled first on a jump:
 * run_frame), then closed. */
static void emit_group(struct emitter *e, struct node *n, const char *err, const char *failed)
{
	FILE *o = e->o;
	const char *name = tmpname(e);
	struct node *s;

	indent(e);
	fputs("{\n", o);
	e->depth++;
	indent(e);
	fprintf(o, "struct gxr_group %s;\n", name);
	indent(e);
	fprintf(o, "gxr_group_open(&%s, ", name);
	if (err)
		fprintf(o, "&%s, ", err);
	else
		fputs("NULL, ", o);
	if (n->pool_.timeout) /* taskgroup(timeout, grace): ms */
		emit_arg(e, n->pool_.timeout);
	else
		fputc('0', o);
	fputs(", ", o);
	if (n->pool_.grace)
		emit_arg(e, n->pool_.grace);
	else
		fputc('0', o);
	fputs(");\n", o);
	push_frame(e, 0);
	e->frames->group = name;
	e->frames->gline = n->line;
	for (s = n->pool_.body->block.stmts; s; s = s->next)
		emit_stmt(e, s);
	pop_frame(e);
	if (failed) {
		indent(e);
		fprintf(o, "%s = %s.failed;\n", failed, name);
	}
	e->depth--;
	indent(e);
	fputs("}\n", o);
}

/* taskgroup { } or { } / ?: the group, then its result (!) in a temporary */
static void lower_group(struct emitter *e, struct node *n)
{
	FILE *o = e->o;
	const char *r = tmpname(e), *err = tmpname(e), *failed = tmpname(e);

	indent(e);
	fprintf(o, "gxs_Error %s;\n", err);
	indent(e);
	fprintf(o, "int %s = 0;\n", failed);
	emit_group(e, n, err, failed);
	indent(e);
	fprintf(o, "gxr_res_void const %s = %s ? (gxr_res_void){ .ok = false, .err = %s } : (gxr_res_void){ .ok = true };\n",
	        r, failed, err);
	become_ref(n, r);
}

/* select { arms }: each arm's channel and value evaluated in order, then
 * gxr_select picks the arm (turning a counter of its own, per thread);
 * that arm's body runs. Returns the variable holding the arm's number (-1:
 * cancelled). */
static const char *emit_select(struct emitter *e, struct node *n)
{
	FILE *o = e->o;
	const char *arms = tmpname(e), *k = tmpname(e), *turn = tmpname(e), *ms = "-1", *saved = e->sel;
	struct node *arm;
	int nops = 0, dflt = 0, i;

	for (arm = n->match.arms; arm; arm = arm->next)
		if (!arm->arm.is_else)
			nops++;
		else if (arm->arm.is_else == 1)
			dflt = 1;
	indent(e);
	fprintf(o, "int %s;\n", k);
	indent(e);
	fputs("{\n", o);
	e->depth++;
	indent(e);
	fprintf(o, "static GXR_TLS unsigned %s;\n", turn);
	indent(e);
	fprintf(o, "struct gxr_selarm %s[%d];\n", arms, nops ? nops : 1);
	for (arm = n->match.arms, i = 0; arm; arm = arm->next) {
		struct node *op = arm->arm.pats, *call, *base;
		const struct type *ct;
		const char *ch, *v;

		if (arm->arm.is_else == 2) {
			prep(e, op);
			ms = tmpname(e);
			indent(e);
			fprintf(o, "int64_t const %s = ", ms);
			emit_arg(e, op);
			fputs(";\n", o);
			continue;
		}
		if (arm->arm.is_else)
			continue;
		call = op->kind == N_LET ? op->let.value : op;
		base = call->call.callee->field.base;
		ct = base->ty;
		prep(e, base);
		ch = tmpname(e);
		v = tmpname(e);
		indent(e);
		fprintf(o, "%s const %s = ", ct->cname, ch);
		emit_arg(e, base);
		fputs(";\n", o);
		if (call->call.callee->field.name[0] == 's') { /* send: the value, copied in only if sent */
			prep(e, call->call.args);
			indent(e);
			emit_type(e, ct->elem);
			fprintf(o, " %s = ", v);
			emit_arg(e, call->call.args);
			fputs(";\n", o);
			indent(e);
			fprintf(o, "%s[%d] = (struct gxr_selarm){ .c = %s, .send = 1, .v = &%s, .own = %s };\n", arms, i, ch,
			        v, is_owned(ct->elem) ? cat2(e, "gxr_vown_", type_mangle(e->a, ct->elem)) : "NULL");
		} else {
			indent(e);
			emit_type(e, ct->elem);
			fprintf(o, " %s;\n", v);
			indent(e);
			fprintf(o, "%s[%d] = (struct gxr_selarm){ .c = %s, .send = 0, .v = &%s, .own = NULL };\n", arms, i,
			        ch, v);
		}
		i++;
	}
	indent(e);
	fprintf(o, "%s = gxr_select(%s, %d, &%s, %d, %s, %s);\n", k, arms, nops, turn, dflt, ms, at(e, n->line));
	e->sel = arms;
	for (arm = n->match.arms, i = 0; arm; arm = arm->next) {
		indent(e);
		if (arm->arm.is_else)
			fprintf(o, "if (%s == %d)\n", k, nops);
		else
			fprintf(o, "if (%s == %d)\n", k, i++);
		emit_stmt(e, arm->arm.body);
	}
	e->sel = saved;
	e->depth--;
	indent(e);
	fputs("}\n", o);
	return k;
}

/* select { } or { } / ?: its result, failed when the task was cancelled */
static void lower_select(struct emitter *e, struct node *n)
{
	const char *k = emit_select(e, n), *r = tmpname(e);

	indent(e);
	fprintf(e->o, "gxr_res_void const %s = %s < 0 ? (gxr_res_void){ .ok = false, .err = gxr_cancel_error() } : "
	        "(gxr_res_void){ .ok = true };\n", r, k);
	become_ref(n, r);
}

/* ---- pools on the way out of a function ----
 * A value returned (or an error propagated by ?) from inside pools may live
 * in them. It is copied into the arena the function was entered with
 * (gxt_fa) before the pools are freed. */

static int crosses_pool(const struct emitter *e)
{
	const struct dframe *f;

	for (f = e->frames; f; f = f->up)
		if (f->pool)
			return 1;
	return 0;
}

static int needs_out(const struct type *r)
{
	if (r->kind == TY_RESULT)
		return 1;
	if (r->kind == TY_OPTION)
		return !is_bareopt(r) && is_region(r->elem);
	return is_region(r);
}

static const char *copy_out(struct emitter *e, const char *v, const struct type *r, int line)
{
	FILE *o = e->o;
	const char *s = tmpname(e), *out = tmpname(e);

	indent(e);
	fprintf(o, "struct gxr_arena *const %s = gxr_cur;\n", s);
	indent(e);
	fputs("gxr_cur = gxt_fa;\n", o);
	indent(e);
	emit_type(e, r);
	fprintf(o, " %s = %s;\n", out, v);
	if (r->kind == TY_RESULT || r->kind == TY_OPTION) {
		if (is_region(r->elem)) {
			indent(e);
			fprintf(o, "%s.val = gxr_copy_%s(%s.val, %s);\n", out, copy_sfx(e, r->elem), out, at(e, line));
		}
		if (r->kind == TY_RESULT) {
			indent(e);
			fprintf(o, "%s.err.f_msg = gxr_copy_str(%s.err.f_msg, %s);\n", out, out, at(e, line));
		}
	} else {
		indent(e);
		fprintf(o, "%s = gxr_copy_%s(%s, %s);\n", out, copy_sfx(e, r), out, at(e, line));
	}
	indent(e);
	fprintf(o, "gxr_cur = %s;\n", s);
	return out;
}

static const char *copy_err_out(struct emitter *e, const char *err, int line)
{
	FILE *o = e->o;
	const char *s = tmpname(e), *out = tmpname(e);

	indent(e);
	fprintf(o, "struct gxr_arena *const %s = gxr_cur;\n", s);
	indent(e);
	fputs("gxr_cur = gxt_fa;\n", o);
	indent(e);
	fprintf(o, "gxs_Error %s = %s;\n", out, err);
	indent(e);
	fprintf(o, "%s.f_msg = gxr_copy_str(%s.f_msg, %s);\n", out, out, at(e, line));
	indent(e);
	fprintf(o, "gxr_cur = %s;\n", s);
	return out;
}

static void emit_block_in(struct emitter *e, struct node *b, int loop)
{
	struct node *s;

	fputs("{\n", e->o);
	e->depth++;
	push_frame(e, loop);
	if (b->block.nowait && check_uses_tasks()) { /* nowait { }: the backstop's count, left on every way out */
		indent(e);
		fputs("gxr_nowait_enter();\n", e->o);
		e->frames->defers = raw_defer(e, b, "gxr_nowait_leave();");
	}
	for (s = b->block.stmts; s; s = s->next)
		emit_stmt(e, s);
	pop_frame(e);
	e->depth--;
	indent(e);
	fputc('}', e->o);
}

static void emit_block(struct emitter *e, struct node *b)
{
	emit_block_in(e, b, 0);
}

static enum tok_kind base_op(enum tok_kind op)
{
	switch (op) {
	case T_ADD_ASSIGN: case T_INC: return T_PLUS;
	case T_SUB_ASSIGN: case T_DEC: return T_MINUS;
	case T_MUL_ASSIGN: return T_STAR;
	case T_ADDW_ASSIGN: return T_ADDW;
	case T_SUBW_ASSIGN: return T_SUBW;
	case T_MULW_ASSIGN: return T_MULW;
	case T_DIV_ASSIGN: return T_SLASH;
	case T_MOD_ASSIGN: return T_PERCENT;
	case T_AND_ASSIGN: return T_AMP;
	case T_OR_ASSIGN:  return T_PIPE;
	case T_XOR_ASSIGN: return T_CARET;
	case T_SHL_ASSIGN: return T_SHL;
	case T_SHR_ASSIGN: return T_SHR;
	default:           return op;
	}
}

/* m[k] op= v: the map and the key first, then the value (reading m[k] first
 * for op=), then one put. No pointer into the table is held while v runs:
 * v may insert into m and make it grow. */
static void emit_map_assign(struct emitter *e, struct node *lhs, enum tok_kind op, struct node *rhs, int line)
{
	FILE *o = e->o;
	struct node *m = lhs->index.base, *k = lhs->index.index, *val = rhs;

	prep(e, lhs);
	if (!stable(m))
		hoist(e, m);
	if (!stable(k))
		hoist(e, k);
	if (!val) {
		val = node_new(e->a, N_INT, line, 0);
		val->raw.text = "1";
		val->ty = lhs->ty;
	}
	if (op != T_ASSIGN) {
		struct node *cur = node_new(e->a, N_INDEX, line, 0), *b;

		*cur = *lhs;
		cur->next = NULL;
		b = node_new(e->a, N_BINARY, line, 0);
		b->bin.op = base_op(op);
		b->bin.lhs = cur;
		b->bin.rhs = val;
		b->ty = lhs->ty;
		val = b;
	}
	prep(e, val);
	if (emit_prov && (has_ref_(lhs->ty, 1) || has_ref_(k->ty, 1))) {
		/* -P: what the map stores as it is (of the value, a pointer key) must outlive the map */
		const char *dst;

		hoist(e, m);
		hoist(e, k);
		hoist(e, val);
		dst = strfmt(e, "gxr_prov_dst(%s, NULL, %s)", m->ident.name, at(e, line));
		if (has_ref_(lhs->ty, 1)) {
			indent(e);
			fprintf(o, "%s\n", prov_stmt_(e, lhs->ty, 1, dst, val->ident.name, at(e, line)));
		}
		if (has_ref_(k->ty, 1)) {
			indent(e);
			fprintf(o, "%s\n", prov_stmt_(e, k->ty, 1, dst, k->ident.name, at(e, line)));
		}
	}
	indent(e);
	fprintf(o, "gxr_mapput_%s(", map_sfx(m->ty));
	emit_arg(e, m);
	fputs(", ", o);
	emit_arg(e, k);
	fputs(", ", o);
	emit_arg(e, val);
	fprintf(o, ", %s);\n", at(e, line));
}

/* Is the address of target fixed while the statement runs, so C may compute
 * it whenever it likes? Fields of a variable are (stable_addr), and fields
 * through a pointer that is itself stable (stable() covers immutable
 * bindings and fields of them): nothing else can change such a path. */
static int fixed_target(const struct node *n)
{
	switch (n->kind) {
	case N_IDENT:
		return 1;
	case N_FIELD:
		if (!n->field.base->ty || is_cfield(n))
			return 0;
		if (n->field.base->ty->kind == TY_PTR)
			return stable(n->field.base);
		return fixed_target(n->field.base);
	case N_UNARY:
		return n->unary.op == T_STAR && stable(n->unary.operand);
	default:
		return 0;
	}
}

/* Does target lie in a slice's elements, which a push may move? Not behind a
 * pointer read on the way (structs never move), not in a map (map targets
 * are written by a lookup after v anyway). */
static int moves(const struct node *n)
{
	switch (n->kind) {
	case N_FIELD:
		if (!n->field.base->ty || n->field.base->ty->kind == TY_PTR)
			return 0;
		return moves(n->field.base);
	case N_INDEX:
		return n->index.base->ty->kind == TY_SLICE || moves(n->index.base);
	default:
		return 0;
	}
}

/* Evaluates the operands of a target path (indexes, pointers, anything
 * computed), left to right, into temporaries, but not the slice headers it
 * goes through: those are read again when the target is located, after the
 * value, so a value that grows the slice is written into its new elements
 * (SPEC 5.3). */
static void pin(struct emitter *e, struct node *n)
{
	switch (n->kind) {
	case N_IDENT:
		return;
	case N_FIELD:
		if (!n->field.base->ty || is_cfield(n))
			return;
		if (n->field.base->ty->kind != TY_PTR) {
			pin(e, n->field.base);
			return;
		}
		break; /* the pointer, as any operand */
	case N_UNARY: /* (*p)[i], from p[i] on a &[]T: the pointer, not the header behind it */
		if (n->unary.op == T_STAR) {
			prep(e, n->unary.operand);
			if (!stable(n->unary.operand))
				hoist(e, n->unary.operand);
			return;
		}
		break;
	case N_INDEX:
		if (n->index.base->ty->kind == TY_SLICE) {
			pin(e, n->index.base);
			prep(e, n->index.index);
			if (!stable(n->index.index))
				hoist(e, n->index.index);
			return;
		}
		break;
	default:
		break;
	}
	if (n->kind == N_FIELD)
		n = n->field.base;
	prep(e, n);
	if (!stable(n))
		hoist(e, n);
}

/* x op= v as C's own compound assignment: where C's arithmetic is the
 * language's (unsigned of int's width or more, floats; bitwise operators on
 * any integer) */
static const char *compound_op(enum tok_kind op, const struct type *t)
{
	if (t->kind == TY_FLOAT || (t->kind == TY_INT && wraps(t))) {
		if (op == (t->kind == TY_FLOAT ? T_PLUS : T_ADDW))
			return "+=";
		if (op == (t->kind == TY_FLOAT ? T_MINUS : T_SUBW))
			return "-=";
		if (op == (t->kind == TY_FLOAT ? T_STAR : T_MULW))
			return "*=";
	}
	if (t->kind == TY_INT && (op == T_AMP || op == T_PIPE || op == T_CARET))
		return op == T_AMP ? "&=" : op == T_PIPE ? "|=" : "^=";
	return NULL;
}

/* lhs op= rhs (rhs NULL for ++/--). Order: the target's address, then its old
 * value (for op=), then rhs. x op= y is x = x op y through the same checked,
 * wrapping expression code. */
static void emit_assign(struct emitter *e, struct node *lhs, enum tok_kind op,
                        struct node *rhs, int line)
{
	FILE *o = e->o;
	struct type *t = lhs->ty;
	struct node *target = lhs, *val = rhs;
	const char *fb = emit_prov ? prov_fallback(e, lhs) : NULL; /* before target is rewritten */

	if (lhs->kind == N_INDEX && lhs->index.base->ty->kind == TY_MAP) {
		emit_map_assign(e, lhs, op, rhs, line);
		return;
	}
	if (lhs->kind == N_FIELD) { /* m[k].f op= v: m, k, then v, then one lookup and the write */
		struct node *ix = lhs;

		while (ix->kind == N_FIELD && ix->field.base->ty->kind != TY_PTR)
			ix = ix->field.base;
		if (ix->kind == N_INDEX && ix->index.base->ty->kind == TY_MAP && !ix->copy) {
			prep(e, lhs);
			if (!stable(ix->index.base))
				hoist(e, ix->index.base);
			if (!stable(ix->index.index))
				hoist(e, ix->index.index);
			if (val) {
				prep(e, val);
				if (!stable(val))
					hoist(e, val);
			}
		}
	}
	if (val && !pure(val) && moves(lhs)) {
		/* the target's operands, then the value (the old one first for op=),
		 * then the element is located: v may have grown the slice */
		pin(e, lhs);
		if (op != T_ASSIGN) {
			struct node *cur = node_new(e->a, N_IDENT, line, 0), *b;

			*cur = *lhs; /* a copy: hoisting the read leaves the target as it is */
			cur->next = NULL;
			b = node_new(e->a, N_BINARY, line, 0);
			b->bin.op = base_op(op);
			b->bin.lhs = cur;
			b->bin.rhs = val;
			b->ty = t;
			val = b;
			op = T_ASSIGN;
		}
		prep(e, val);
		if (!stable(val))
			hoist(e, val);
	}
	if (!fixed_target(lhs)) {
		const char *name = tmpname(e);
		struct node *p;

		prep(e, lhs);
		indent(e);
		emit_type(e, t);
		fprintf(o, "*const %s = ", name);
		emit_addr(e, lhs);
		fputs(";\n", o);
		p = node_new(e->a, N_IDENT, line, 0);
		p->ident.name = name;
		p->ty = type_ptr(e->a, t);
		target = node_new(e->a, N_UNARY, line, 0);
		target->unary.op = T_STAR;
		target->unary.operand = p;
		target->ty = t;
	}
	if (!val) {
		val = node_new(e->a, N_INT, line, 0);
		val->raw.text = "1";
		val->ty = t;
	}
	if (op != T_ASSIGN) {
		struct node *cur = node_new(e->a, N_IDENT, line, 0), *b;
		const char *cop = compound_op(base_op(op), t);

		*cur = *target; /* a copy: hoisting may rewrite the read, never the target */
		cur->next = NULL;
		b = node_new(e->a, N_BINARY, line, 0);
		b->bin.op = base_op(op);
		b->bin.lhs = cur;
		b->bin.rhs = val;
		b->ty = t;
		prep(e, b);
		if (cop && !(cur->kind == N_IDENT && !cur->sym)) {
			/* the old value wasn't hoisted: nothing in v can change x first */
			indent(e);
			/* x++ binds tighter than *p: (*p)++, from a pinned element */
			emit_in(e, target, !rhs && (op == T_INC || op == T_DEC) ? P_POSTFIX : P_UNARY);
			if (!rhs && (op == T_INC || op == T_DEC))
				fputs(op == T_INC ? "++" : "--", o);
			else {
				fprintf(o, " %s ", cop);
				emit_arg(e, b->bin.rhs);
			}
			fputs(";\n", o);
			prov_store(e, target, t, fb, line);
			return;
		}
		val = b;
	}
	prep(e, val);
	indent(e);
	emit_in(e, target, P_UNARY);
	fputs(" = ", o);
	emit_arg(e, val);
	fputs(";\n", o);
	prov_store(e, target, t, fb, line);
}

static void emit_for(struct emitter *e, struct node *n);

/* A loop, with a label after it when a break inside a switch needs one */
static void emit_loop(struct emitter *e, struct node *n)
{
	int sw = e->sw, brk = e->brk, used = e->brk_used;

	e->sw = 0;
	e->brk = e->tmp++;
	e->brk_used = 0;
	emit_for(e, n);
	if (e->brk_used) {
		indent(e);
		fprintf(e->o, "gxt_brk%d:;\n", e->brk);
	}
	e->sw = sw;
	e->brk = brk;
	e->brk_used = used;
}

/* Does a block end in a jump (so a break after it is dead)? */
static int ends_in_jump(const struct node *body)
{
	const struct node *s = body->block.stmts;

	while (s && s->next)
		s = s->next;
	return s && leaves(s); /* return, break, continue, panic, exit (_Noreturn: tcc needs no break after) */
}

/* match on an enum -> switch (x.tag) { case gxk_E_V: { payload binding; ... break; } ... }
 * on x itself when it is a variable or *p, else on a copy. A break in an
 * arm leaves the enclosing loop through a goto (emit_loop). The checker
 * proved the match exhaustive, so the last arm, if not else, is also the
 * default. */
static void emit_match_enum(struct emitter *e, struct node *n)
{
	FILE *o = e->o;
	struct node *x = n->match.expr;
	const struct type *t = x->ty;
	struct node *arm, *p, *s;
	const char *subj; /* "v_x.", "v_p->" or "gxt_mN." */
	int has_else = 0, held = 0; /* held: in a temporary, in a block of its own */

	for (arm = n->match.arms; arm; arm = arm->next)
		has_else |= arm->arm.is_else;
	if (x->kind == N_IDENT && x->sym && x->sym->kind == SYM_VAR) {
		subj = strfmt(e, "v_%s.", x->ident.name);
	} else if (x->kind == N_UNARY && x->unary.op == T_STAR && x->unary.operand->kind == N_IDENT &&
	           x->unary.operand->sym && x->unary.operand->sym->kind == SYM_VAR) {
		subj = strfmt(e, "v_%s->", x->unary.operand->ident.name);
	} else {
		int k = e->tmp++;

		indent(e);
		fputs("{\n", o);
		e->depth++;
		prep(e, x);
		indent(e);
		emit_type(e, t);
		fprintf(o, " const gxt_m%d = ", k);
		emit_arg(e, x);
		fputs(";\n", o);
		subj = strfmt(e, "gxt_m%d.", k);
		held = 1;
	}
	indent(e);
	fprintf(o, "switch (%stag) {\n", subj);
	e->sw++;
	for (arm = n->match.arms; arm; arm = arm->next) {
		if (!arm->arm.pats) {
			indent(e);
			fputs("default:", o);
		} else {
			for (p = arm->arm.pats; p; p = p->next) {
				indent(e);
				fprintf(o, "case %s:", tag_at(e, t, p->aux));
				if (p->next)
					fputc('\n', o);
			}
			if (!arm->next && !has_else) {
				fputc('\n', o);
				indent(e);
				fputs("default:", o);
			}
		}
		fputs(" {\n", o);
		e->depth++;
		push_frame(e, 0);
		if (arm->sym) {
			indent(e);
			fprintf(o, "%s const v_%s = %su.v_%s;", arm->ty->cname, arm->sym->name, subj,
			        arm->arm.pats->call.callee->ident.name);
			mark_unread(e, arm->sym, arm->sym->name);
			fputc('\n', o);
		}
		for (s = arm->arm.body->block.stmts; s; s = s->next)
			emit_stmt(e, s);
		if (ends_in_jump(arm->arm.body)) {
			/* the jump ran the defers it leaves (run_defers): the frame's own
			 * cleanup here would be dead code after it, and C compilers take
			 * a case ending in a statement other than the jump as falling
			 * through into the next (gcc -Wimplicit-fallthrough) */
			e->frames = e->frames->up;
		} else {
			pop_frame(e);
			indent(e);
			fputs("break;\n", o);
		}
		e->depth--;
		indent(e);
		fputs("}\n", o);
	}
	e->sw--;
	indent(e);
	fputs("}\n", o);
	if (held) {
		e->depth--;
		indent(e);
		fputs("}\n", o);
	}
}

/* match on an integer, string or bool -> T const m = x; if (m == a) { ... }
 * else if ... else { ... } (the arms are constants, which C's case labels
 * may reject: C constants need not be constant expressions). The checker
 * proved the match exhaustive, so the last arm needs no test. */
static void emit_match(struct emitter *e, struct node *n)
{
	FILE *o = e->o;
	const struct type *t = n->match.expr->ty;
	struct node *arm, *p, *s;
	int k;

	if (t->kind == TY_ENUM) {
		emit_match_enum(e, n);
		return;
	}
	k = e->tmp++;
	indent(e);
	fputs("{\n", o);
	e->depth++;
	prep(e, n->match.expr);
	indent(e);
	emit_type(e, t);
	fprintf(o, " const gxt_m%d = ", k);
	emit_arg(e, n->match.expr);
	fprintf(o, n->match.arms->next ? ";\n" : "; (void)gxt_m%d;\n", k); /* only else: unused */
	indent(e);
	for (arm = n->match.arms; arm; arm = arm->next) {
		if (arm != n->match.arms)
			fputs(" else ", o);
		if (arm->next) {
			fputs("if (", o);
			for (p = arm->arm.pats; p; p = p->next) {
				if (p != arm->arm.pats)
					fputs(" || ", o);
				if (t == &ty_string) {
					fprintf(o, "gxr_str_eq(gxt_m%d, ", k);
					emit_arg(e, p);
					fputc(')', o);
				} else {
					fprintf(o, "gxt_m%d == ", k);
					emit_in(e, p, P_SHIFT);
				}
			}
			fputs(") ", o);
		}
		fputs("{\n", o);
		e->depth++;
		push_frame(e, 0);
		for (s = arm->arm.body->block.stmts; s; s = s->next)
			emit_stmt(e, s);
		pop_frame(e);
		e->depth--;
		indent(e);
		fputc('}', o);
	}
	fputc('\n', o);
	e->depth--;
	indent(e);
	fputs("}\n", o);
}

static void emit_if(struct emitter *e, struct node *n)
{
	FILE *o = e->o;
	struct node *els = n->if_.els;

	fputs("if (", o);
	emit_arg(e, n->if_.cond); /* if v := opt: the option, hoisted to a temporary */
	if (n->if_.bind && !is_bareopt(n->if_.cond->ty))
		fputs(".ok", o);
	fputs(") ", o);
	if (n->if_.bind) { /* v first, then the block */
		struct node *b = n->if_.bind, *s;

		fputs("{\n", o);
		e->depth++;
		indent(e);
		emit_type(e, b->ty);
		fprintf(o, " const v_%s = ", b->let.name);
		emit_arg(e, n->if_.cond);
		fputs(is_bareopt(n->if_.cond->ty) ? ";" : ".val;", o);
		mark_unread(e, b->sym, b->let.name);
		fputc('\n', o);
		push_frame(e, 0);
		for (s = n->if_.then->block.stmts; s; s = s->next)
			emit_stmt(e, s);
		pop_frame(e);
		e->depth--;
		indent(e);
		fputc('}', o);
	} else {
		emit_block(e, n->if_.then);
	}
	if (!els)
		return;
	if (els->kind != N_IF) {
		fputs(" else ", o);
		emit_block(e, els);
	} else if (els->if_.bind || needs_hoist(e, els->if_.cond)) {
		/* the else-if condition's hoists (an option to bind: its temporary)
		 * must not run before the first condition */
		fputs(" else {\n", o);
		e->depth++;
		line_dir(e, els->line);
		prep(e, els->if_.cond);
		if (els->if_.bind)
			hoist(e, els->if_.cond);
		indent(e);
		emit_if(e, els);
		fputc('\n', o);
		e->depth--;
		indent(e);
		fputc('}', o);
	} else {
		fputs(" else ", o);
		emit_if(e, els);
	}
}

/* A defer of the emitter's own: one line of C, run when the frame is left
 * by any path. */
static struct dnode *raw_defer(struct emitter *e, const struct node *at, const char *text)
{
	struct node *x = node_new(e->a, N_CBLOCK, at->line, at->col);
	struct dnode *d = ARENA_NEW(e->a, struct dnode);

	x->raw.text = text;
	x->raw.name = "pool"; /* emitter-made: indented like the code around it */
	d->stmt = x;
	return d;
}

static void emit_for(struct emitter *e, struct node *n)
{
	FILE *o = e->o;
	struct node *s;
	int borrow;

	if (n->for_.coll && n->for_.coll->ty->kind == TY_MAP) {
		/* for k[, v] in m: entries in insertion order, those present at the start */
		const struct type *mt = n->for_.coll->ty;
		const char *kn = n->for_.idx ? n->for_.idx : n->for_.var;
		int k = e->tmp++;

		indent(e);
		fputs("{\n", o);
		e->depth++;
		prep(e, n->for_.coll);
		indent(e);
		fprintf(o, "%s const gxt_c%d = ", mt->cname, k);
		emit_arg(e, n->for_.coll);
		fprintf(o, ";\n");
		indent(e);
		fprintf(o, "size_t const gxt_n%d = gxt_c%d->n;\n", k, k);
		/* k and v are the entry itself, read in place (each use copies what it
		 * takes out): a borrow names the entry, so overwriting or deleting it
		 * in the body leaves its old copy alive to the end of the iteration */
		borrow = (n->for_.idx ? n->for_.isym : n->sym)->borrowed || (n->for_.idx && n->sym->borrowed);
		if (borrow) {
			indent(e);
			fprintf(o, "struct gxr_borrow gxt_b%d;\n", k);
			indent(e);
			fprintf(o, "gxr_borrow_enter(&gxt_b%d, gxt_c%d);\n", k, k);
			indent(e);
			fprintf(o, "gxt_b%d.loop = true;\n", k); /* (GX_BORROW_TRAP) */
			push_frame(e, 0); /* leaving the loop by any path ends the borrow */
			e->frames->defers = raw_defer(e, n, strfmt(e, "gxr_borrow_leave(&gxt_b%d);", k));
		}
		indent(e);
		fprintf(o, "for (size_t gxt_i%d = 0; gxt_i%d < gxt_n%d && gxt_i%d < gxt_c%d->n; gxt_i%d++) {\n",
		        k, k, k, k, k, k);
		e->depth++;
		indent(e);
		fprintf(o, "if (gxt_c%d->dead[gxt_i%d])\n", k, k);
		indent(e);
		fputs("\tcontinue;\n", o);
		if (borrow) {
			indent(e);
			fprintf(o, "gxr_borrow_hold(&gxt_b%d, gxt_i%d);\n", k, k);
		}
		indent(e);
		emit_type(e, mt->key);
		fprintf(o, " const v_%s = gxr_mapkey_%s(gxt_c%d, gxt_i%d);", kn, map_sfx(mt), k, k);
		mark_unread(e, n->for_.idx ? n->for_.isym : n->sym, kn);
		fputc('\n', o);
		if (n->for_.idx) {
			indent(e);
			emit_type(e, mt->elem);
			fprintf(o, " const v_%s = gxr_mapval_%s(gxt_c%d, gxt_i%d);", n->for_.var, map_sfx(mt), k, k);
			mark_unread(e, n->sym, n->for_.var);
			fputc('\n', o);
		}
		push_frame(e, 1);
		if (borrow) /* the end of an iteration, by continue too */
			e->frames->defers = raw_defer(e, n, strfmt(e, "gxr_borrow_release(&gxt_b%d);", k));
		for (s = n->for_.body->block.stmts; s; s = s->next)
			emit_stmt(e, s);
		pop_frame(e);
		e->depth--;
		indent(e);
		fputs("}\n", o);
		if (borrow && e->brk_used) { /* break from a switch: still inside the borrow */
			indent(e);
			fprintf(o, "gxt_brk%d:;\n", e->brk);
			e->brk_used = 0;
		}
		if (borrow)
			pop_frame(e);
		e->depth--;
		indent(e);
		fputs("}\n", o);
	} else if (n->for_.coll) { /* for [i,] x in xs: xs is evaluated once */
		int k = e->tmp++;

		indent(e);
		fputs("{\n", o);
		e->depth++;
		prep(e, n->for_.coll);
		indent(e);
		emit_type(e, n->for_.coll->ty);
		fprintf(o, " const gxt_c%d = ", k);
		emit_arg(e, n->for_.coll);
		fputs(";\n", o);
		indent(e);
		fprintf(o, "for (size_t gxt_i%d = 0; gxt_i%d < gxt_c%d.len; gxt_i%d++) {\n", k, k, k, k);
		e->depth++;
		if (n->for_.idx) {
			indent(e);
			fprintf(o, "int64_t const v_%s = (int64_t)gxt_i%d;", n->for_.idx, k);
			mark_unread(e, n->for_.isym, n->for_.idx);
			fputc('\n', o);
		}
		if (!n->for_.is_mut) { /* (for mut x: each use of x is xs[i]) */
			indent(e);
			emit_type(e, n->ty);
			fprintf(o, " const v_%s = %sgxt_c%d.ptr[gxt_i%d];", n->for_.var,
			        n->for_.coll->ty == &ty_string ? "(uint8_t)" : "", k, k);
			mark_unread(e, n->sym, n->for_.var);
			fputc('\n', o);
		}
		push_frame(e, 1);
		for (s = n->for_.body->block.stmts; s; s = s->next)
			emit_stmt(e, s);
		pop_frame(e);
		e->depth--;
		indent(e);
		fputs("}\n", o);
		e->depth--;
		indent(e);
		fputs("}\n", o);
	} else if (n->for_.var) {
		int k = e->tmp++;
		const char *v = n->for_.var;

		indent(e);
		fputs("{\n", o);
		e->depth++;
		prep(e, n->for_.lo);
		indent(e);
		emit_type(e, n->ty);
		fprintf(o, " const gxt_lo%d = ", k);
		emit_arg(e, n->for_.lo);
		fputs(";\n", o);
		prep(e, n->for_.hi);
		indent(e);
		emit_type(e, n->ty);
		fprintf(o, " const gxt_hi%d = ", k);
		emit_arg(e, n->for_.hi);
		fputs(";\n", o);
		indent(e);
		fputs("for (", o);
		emit_type(e, n->ty);
		fprintf(o, " v_%s = gxt_lo%d; v_%s < gxt_hi%d; v_%s++) ", v, k, v, k, v);
		emit_block_in(e, n->for_.body, 1);
		fputc('\n', o);
		e->depth--;
		indent(e);
		fputs("}\n", o);
	} else if (n->for_.cond && needs_hoist(e, n->for_.cond)) {
		/* hoists must rerun on every iteration */
		indent(e);
		fputs("for (;;) {\n", o);
		e->depth++;
		push_frame(e, 1);
		prep(e, n->for_.cond);
		indent(e);
		fputs("if (!", o);
		emit_expr(e, n->for_.cond);
		fputs(")\n", o);
		indent(e);
		fputs("\tbreak;\n", o);
		for (s = n->for_.body->block.stmts; s; s = s->next)
			emit_stmt(e, s);
		pop_frame(e);
		e->depth--;
		indent(e);
		fputs("}\n", o);
	} else if (n->for_.cond) {
		indent(e);
		fputs("while (", o);
		emit_arg(e, n->for_.cond);
		fputs(") ", o);
		emit_block_in(e, n->for_.body, 1);
		fputc('\n', o);
	} else {
		indent(e);
		fputs("for (;;) ", o);
		emit_block_in(e, n->for_.body, 1);
		fputc('\n', o);
	}
}

/* The arena a push grows its slice in (the checker's aux): the pool at that
 * depth, the function's entry arena (depth 0), or the global arena. */
static const char *push_arena(struct emitter *e, int aux)
{
	const struct dframe *f;
	int k = 0;

	if (aux < 0)
		return "&gxr_global";
	if (aux == 1)
		return "gxt_fa";
	for (f = e->frames; f; f = f->up)
		if (f->pool)
			k++;
	for (f = e->frames; f; f = f->up) {
		if (!f->pool)
			continue;
		if (k == aux - 1)
			return cat2(e, "&", f->arena);
		k--;
	}
	die("emit: no pool at depth %d", aux - 1);
	return NULL; /* not reached */
}

static int is_push(const struct node *n) /* s.push(v) or s.extend(vs) */
{
	const struct node *callee = n->call.callee;

	return !callee->sym && callee->kind == N_FIELD && callee->field.base->ty->kind == TY_SLICE &&
	       (strcmp(callee->field.name, "push") == 0 || strcmp(callee->field.name, "extend") == 0);
}

static int is_insert(const struct node *n) /* s.insert(i, v) */
{
	const struct node *callee = n->call.callee;

	return !callee->sym && callee->kind == N_FIELD && callee->field.base->ty->kind == TY_SLICE &&
	       strcmp(callee->field.name, "insert") == 0;
}

/* -P, after a push (from NULL: the last element) or an extend (from: the old
 * length): check the storage, and the new elements, against the arena the
 * slice header is in (its address, or fb: where the local holding it was
 * declared) */
static void prov_tail(struct emitter *e, const struct node *base, const char *name, const char *from, const char *fb,
                      int line)
{
	FILE *o = e->o;

	if (!emit_prov)
		return;
	indent(e); /* the storage, wherever growth put it, must live as long as the slice */
	fputs("gxr_prov_p(gxr_prov_heap(gxr_prov_dst(", o);
	if (name)
		fputs(name, o);
	else
		emit_addr(e, base);
	fprintf(o, ", %s, %s)), (", fb, at(e, line));
	if (name)
		fputs(name, o);
	else
		emit_addr(e, base);
	fprintf(o, ")->ptr, %s);\n", at(e, line));
	if (!has_ref(base->ty->elem))
		return;
	indent(e);
	fprintf(o, "gxr_prov_tail_%s(gxr_prov_heap(gxr_prov_dst(", slice_sfx(base->ty));
	if (name)
		fputs(name, o);
	else
		emit_addr(e, base);
	fprintf(o, ", %s, %s)), ", fb, at(e, line));
	if (name)
		fputs(name, o);
	else
		emit_addr(e, base);
	if (from) {
		fprintf(o, ", %s, %s);\n", from, at(e, line));
		return;
	}
	fputs(", (", o);
	if (name)
		fputs(name, o);
	else
		emit_addr(e, base);
	fprintf(o, ")->len - 1, %s);\n", at(e, line));
}

/* Writes base's address into a temporary (its name), unless &base can be
 * written wherever it is needed (NULL) */
static const char *recv_addr(struct emitter *e, struct node *base)
{
	const char *name;

	if (fixed_target(base))
		return NULL;
	name = tmpname(e);
	prep(e, base);
	indent(e);
	emit_type(e, base->ty);
	fprintf(e->o, "*const %s = ", name);
	emit_addr(e, base);
	fputs(";\n", e->o);
	return name;
}

static void emit_recv(struct emitter *e, const struct node *base, const char *name)
{
	if (name)
		fputs(name, e->o);
	else
		emit_addr(e, base);
}

/* s.push(v): the receiver's address first (like an assignment target), then v. */
static void emit_push(struct emitter *e, struct node *n)
{
	FILE *o = e->o;
	struct node *base = n->call.callee->field.base, *x = n->call.args;
	const char *name; /* the receiver's address in a temporary, or NULL: &base as it is */
	const char *v, *from = NULL; /* -P: the length before an extend */
	int prov = emit_prov && has_ref(base->ty->elem);
	const char *fb = emit_prov ? prov_fallback(e, base) : NULL; /* -P: before prep rewrites base */

	if (!pure(x) && moves(base)) { /* a[i].xs.push(g()): v before the element is located (SPEC 5.3) */
		pin(e, base);
		prep(e, x);
		if (!stable(x))
			hoist(e, x);
	}
	name = recv_addr(e, base);
	prep(e, x);
	indent(e);
	if (n->call.callee->field.name[0] == 'e') { /* extend: from a slice or (onto []u8) a string */
		if (x->kind == N_IDENT) {
			v = x->sym ? strfmt(e, "v_%s", x->ident.name) : x->ident.name;
		} else {
			v = tmpname(e);
			emit_type(e, x->ty);
			fprintf(o, " const %s = ", v);
			emit_arg(e, x);
			fputs(";\n", o);
			indent(e);
		}
		if (prov) {
			from = tmpname(e);
			fprintf(o, "size_t const %s = (", from);
			if (name)
				fputs(name, o);
			else
				emit_addr(e, base);
			fputs(")->len;\n", o);
			indent(e);
		}
		fprintf(o, "gxr_extend_%s(", slice_sfx(base->ty));
		if (name)
			fputs(name, o);
		else
			emit_addr(e, base);
		fprintf(o, ", %s%s.ptr, %s.len, %s, %s);\n", x->ty == &ty_string ? "(const uint8_t *)" : "", v, v,
		        at(e, n->line), n->aux ? push_arena(e, n->aux) : "gxr_cur");
		prov_tail(e, base, name, from, fb, n->line);
		return;
	}
	fprintf(o, n->aux ? "gxr_push_in_%s(" : "gxr_push_%s(", slice_sfx(base->ty));
	if (name)
		fputs(name, o);
	else
		emit_addr(e, base);
	fputs(", ", o);
	emit_arg(e, x);
	if (n->aux)
		fprintf(o, ", %s, %s);\n", at(e, n->line), push_arena(e, n->aux));
	else
		fprintf(o, ", %s);\n", at(e, n->line));
	prov_tail(e, base, name, NULL, fb, n->line);
}

/* s.insert(i, v): ordered as push is, with i before v */
static void emit_insert(struct emitter *e, struct node *n)
{
	FILE *o = e->o;
	struct node *base = n->call.callee->field.base, *ix = n->call.args, *x = ix->next;
	const char *name, *at_i = NULL; /* -P: the index, read again after the call */
	const char *fb = emit_prov ? prov_fallback(e, base) : NULL; /* -P: before prep rewrites base */
	int first = (!pure(ix) || !pure(x)) && moves(base); /* the arguments before the element is located */

	if (first)
		pin(e, base);
	name = first ? NULL : recv_addr(e, base);
	prep(e, ix);
	if (!stable(ix) && (first || (emit_prov && has_ref(base->ty->elem)) || !pure(ix) || !pure(x)))
		hoist(e, ix);
	prep(e, x);
	if (first) {
		if (!stable(x))
			hoist(e, x);
		name = recv_addr(e, base);
	}
	if (emit_prov && has_ref(base->ty->elem)) {
		at_i = tmpname(e);
		indent(e);
		fprintf(o, "size_t const %s = (size_t)(", at_i);
		emit_expr(e, ix);
		fputs(");\n", o);
	}
	indent(e);
	fprintf(o, "gxr_linsert_%s(", slice_sfx(base->ty));
	emit_recv(e, base, name);
	fputs(", ", o);
	emit_arg(e, ix);
	fputs(", ", o);
	emit_arg(e, x);
	fprintf(o, ", %s, %s);\n", n->aux ? push_arena(e, n->aux) : "gxr_cur", at(e, n->line));
	prov_tail(e, base, name, at_i, fb, n->line); /* the new element and those it shifted */
}

/* -P: what the arguments of spawn point to must live as long as the group
 * g. All of them are evaluated into temporaries first, in order, if any can
 * point into an arena. */
static void prov_spawn(struct emitter *e, struct node *n, const char *g)
{
	struct node *call = n->defer_.body, *callee = call->call.callee, *a;
	struct node *recv = is_method(callee) ? callee->field.base : NULL;
	int refs = recv && has_ref(recv->ty);

	for (a = call->call.args; a; a = a->next)
		refs |= has_ref(a->ty);
	if (!refs)
		return;
	if (recv)
		hoist(e, recv);
	for (a = call->call.args; a; a = a->next)
		hoist(e, a);
	for (a = recv ? recv : call->call.args; a; a = a == recv ? call->call.args : a->next) {
		if (!has_ref(a->ty))
			continue;
		indent(e);
		fprintf(e->o, "%s\n", prov_stmt(e, a->ty, strfmt(e, "gxr_prov_task(%s.arena)", g), a->ident.name,
		                                at(e, n->line)));
	}
}

/* spawn f(args): the arguments, evaluated in order, become a copy of f's
 * argument struct on the new task's stack; gxj_F calls f with it */
static void emit_spawn(struct emitter *e, struct node *n)
{
	FILE *o = e->o;
	struct node *call = n->defer_.body, *callee = call->call.callee, *a;
	const char *g = NULL, *j = strfmt(e, "gxj_%s", fn_cname(e, callee->sym->decl));
	const struct dframe *f;
	int first = 1;

	for (f = e->frames; f && !g; f = f->up)
		g = f->group;
	prep(e, call);
	if (emit_prov)
		prov_spawn(e, n, g);
	indent(e);
	fprintf(o, "gxr_spawn(&%s, %s, &(struct %s){ ", g, j, j);
	if (is_method(callee)) {
		emit_arg(e, callee->field.base);
		first = 0;
	}
	for (a = call->call.args; a; a = a->next, first = 0) {
		if (!first)
			fputs(", ", o);
		emit_arg(e, a);
	}
	if (first)
		fputc('0', o);
	fprintf(o, " }, sizeof(struct %s), %s);\n", j, at(e, n->line));
}

/* per result type T of parallel(n, work): gxr_par_T, which makes the
 * results slice and runs gxq_T(i) on n threads: out[i] = work(i, n) */
static void emit_parallels(struct emitter *e)
{
	FILE *o = e->o;
	int n, i;
	struct type **p = check_parallel_types(&n);

	for (i = 0; i < n; i++) {
		struct type *t = p[i], *ps[2], *ft, *st = type_slice(e->a, t);
		const char *s = type_mangle(e->a, t);

		ps[0] = ps[1] = &ty_int;
		ft = type_fn(e->a, ps, 2, t);
		fprintf(o, "struct gxq_%s { %s work; %s *out; };\n", s, ft->cname, ctype(e, t));
		fprintf(o, "static void gxq_%s(void *p, int32_t i, int32_t n)\n{\n"
		           "\tstruct gxq_%s *c = p;\n\tc->out[i] = c->work.code(c->work.ctx, i, n);\n}\n", s, s);
		fprintf(o, "static inline %s gxr_par_%s(int64_t n, %s work, int line)\n{\n"
		           "\t%s r = { NULL, 0, 0, NULL };\n"
		           "\tstruct gxq_%s c;\n"
		           "\tif (n > 0) {\n"
		           "\t\tr.ptr = gxr_alloc((size_t)n * sizeof *r.ptr, line);\n"
		           "\t\tr.len = r.cap = (size_t)n;\n"
		           "\t}\n"
		           "\tr.a = gxr_pool_of(gxr_cur);\n"
		           "\tc.work = work;\n\tc.out = r.ptr;\n"
		           "\tgxr_parallel(n, gxq_%s, &c, line);\n"
		           "\treturn r;\n}\n", st->cname, s, ft->cname, st->cname, s, s);
	}
}

/* for a spawned function F: struct gxj_F (its arguments) and gxj_F, which
 * a task runs */
static void emit_task_entry(struct emitter *e, const struct node *fn)
{
	FILE *o = e->o;
	const char *j = strfmt(e, "gxj_%s", fn_cname(e, fn));
	const struct node *p;
	int i = 0, n;

	fprintf(o, "struct %s {", j);
	if (fn->fn.recv) {
		fputc(' ', o);
		emit_type(e, fn->fn.recv->ty);
		fprintf(o, " a%d;", i++);
	}
	for (p = fn->fn.params; p; p = p->next) {
		fputc(' ', o);
		emit_type(e, p->ty);
		fprintf(o, " a%d;", i++);
	}
	if (!i)
		fputs(" char none;", o);
	fprintf(o, " };\nstatic void %s(void *p)\n{\n", j);
	if (i)
		fprintf(o, "\tstruct %s *a = p;\n", j);
	else
		fputs("\t(void)p;\n", o);
	if (fn->ty->kind == TY_RESULT) /* a task that may fail: its group's first failure */
		fprintf(o, "\tgxr_res_void const r = %s(", fn_cname(e, fn));
	else
		fprintf(o, "\t%s(", fn_cname(e, fn));
	for (n = 0; n < i; n++)
		fprintf(o, "%sa->a%d", n ? ", " : "", n);
	fputs(");\n", o);
	if (fn->ty->kind == TY_RESULT)
		fputs("\tif (!r.ok)\n\t\tgxr_task_failed(r.err);\n", o);
	fputs("}\n", o);
}

/* The Error that error(...) makes: gxr_err(kind, code, msg), or e itself. */
static void emit_error_value(struct emitter *e, const struct node *v)
{
	FILE *o = e->o;
	const struct node *a = v->call.args;

	if (!a->next && a->ty == type_error_value(e->a)) { /* error(e) */
		emit_arg(e, a);
		return;
	}
	fputs("gxr_err(", o);
	if (a->next) {
		emit_in(e, a, P_POSTFIX);
		fputs(".tag, ", o);
		a = a->next;
	} else {
		fputs("gxk_9ErrorKind_Other, ", o);
	}
	if (a->next) {
		emit_arg(e, a);
		fputs(", ", o);
		a = a->next;
	} else {
		fputs("0, ", o);
	}
	emit_arg(e, a);
	fputc(')', o);
}

/* error(...) returned as a failure (elsewhere it makes an Error value) */
static int is_error_call(const struct node *n)
{
	const struct sym *y;

	if (n->kind != N_CALL || n->ty != &ty_error)
		return 0;
	y = n->call.callee->sym;
	return y && y->kind == SYM_BUILTIN && strcmp(y->name, "error") == 0;
}

/* The value a !T/?T function returns for `return v` (v may be NULL). */
static void emit_wrapped_value(struct emitter *e, struct node *v, const struct type *r)
{
	FILE *o = e->o;

	if (v && v->ty == r) { /* return f(): f's result as it is */
		emit_arg(e, v);
	} else if (v && is_error_call(v)) { /* error(msg), error(kind, msg), error(kind, code, msg), error(e) */
		fprintf(o, "(%s){ .ok = false, .err = ", r->cname);
		emit_error_value(e, v);
		fputs(" }", o);
	} else if (v && v->kind == N_NONE) {
		fprintf(o, "(%s){ .ok = false }", r->cname);
	} else if (v) {
		fprintf(o, "(%s){ .ok = true, .val = ", r->cname);
		emit_arg(e, v);
		fputs(" }", o);
	} else {
		fprintf(o, "(%s){ .ok = true }", r->cname);
	}
}

/* return [v]: v is evaluated first, then every enclosing block's defers run,
 * then the function returns the saved value. */
static void emit_return(struct emitter *e, struct node *n)
{
	FILE *o = e->o;
	struct node *v = n->return_.value;
	struct type *r = e->ret;
	int wrapped = r->kind == TY_RESULT || (r->kind == TY_OPTION && !is_bareopt(r));
	const char *tmp = NULL;

	int prov = emit_prov && v && has_ref(r); /* -P: check what is returned */

	if (v && v->kind == N_NONE && is_bareopt(r))
		v->ty = r; /* none of ?id[T] is 0, not NULL */

	if (v)
		prep(e, v);
	if ((pending(e, 0) || prov) && (v || wrapped)) {
		tmp = tmpname(e);
		indent(e);
		emit_type(e, r);
		fprintf(o, " const %s = ", tmp);
		if (wrapped)
			emit_wrapped_value(e, v, r);
		else
			emit_arg(e, v);
		fputs(";\n", o);
	}
	if (tmp && crosses_pool(e) && needs_out(r))
		tmp = copy_out(e, tmp, r, n->line);
	if (prov) { /* while the pools it leaves are live: it must be the caller's (a local too) */
		indent(e);
		fprintf(o, "*gxr_prov_floor() = gxt_pf; %s *gxr_prov_floor() = NULL;\n",
		        prov_stmt(e, r, e->fa ? "gxt_fa" : "gxr_cur", tmp, at(e, n->line)));
	}
	run_defers(e, 0);
	indent(e);
	if (tmp) {
		fprintf(o, "return %s;\n", tmp);
	} else if (wrapped) {
		fputs("return ", o);
		emit_wrapped_value(e, v, r);
		fputs(";\n", o);
	} else if (v) {
		fputs("return ", o);
		emit_arg(e, v);
		fputs(";\n", o);
	} else {
		fputs("return;\n", o);
	}
}

/* x := m[k] (or a path from it) read in place: m and k once, the entry
 * found, named by a borrow to the end of the block (so overwriting or
 * deleting it there leaves x readable), and the path read from a snapshot
 * of the entry's value (its strings and slices are the map's, held). */
static void borrow_entry(struct emitter *e, struct node *n)
{
	FILE *o = e->o;
	struct node *ix = n->let.value;
	const char *b = tmpname(e), *x = tmpname(e), *v = tmpname(e);
	struct dnode *d;

	for (;;) {
		if (ix->kind == N_FIELD && ix->field.base->ty && ix->field.base->ty->kind != TY_PTR)
			ix = ix->field.base;
		else if ((ix->kind == N_INDEX && ix->index.base->ty->kind != TY_MAP) || ix->kind == N_SLICE)
			ix = ix->kind == N_INDEX ? ix->index.base : ix->slice.base;
		else
			break;
	}
	prep(e, ix->index.base);
	hoist(e, ix->index.base);
	prep(e, ix->index.index);
	hoist(e, ix->index.index);
	indent(e);
	fprintf(o, "struct gxr_borrow %s;\n", b);
	indent(e);
	fprintf(o, "size_t const %s = gxr_mapentry_%s(", x, map_sfx(ix->index.base->ty));
	emit_arg(e, ix->index.base);
	fputs(", ", o);
	emit_arg(e, ix->index.index);
	fprintf(o, ", %s);\n", at(e, n->line));
	indent(e);
	fprintf(o, "gxr_borrow_let(&%s, ", b);
	emit_arg(e, ix->index.base);
	fprintf(o, ", %s);\n", x);
	indent(e);
	emit_type(e, ix->ty);
	fprintf(o, " const %s = gxr_mapval_%s(", v, map_sfx(ix->index.base->ty));
	emit_arg(e, ix->index.base);
	fprintf(o, ", %s);\n", x);
	become_ref(ix, v);
	d = raw_defer(e, n, strfmt(e, "gxr_borrow_leave(&%s);", b));
	d->next = e->frames->defers; /* the newest: runs first, before older defers and the pool */
	e->frames->defers = d;
}

static void emit_stmt(struct emitter *e, struct node *n)
{
	FILE *o = e->o;

	line_dir(e, n->line);
	switch (n->kind) {
	case N_LET:
		if (n->copy)
			borrow_entry(e, n);
		prep(e, n->let.value);
		indent(e);
		emit_type(e, n->ty);
		if (!n->let.is_mut || (n->sym && n->sym->kind == SYM_VAR && !n->sym->modified && !n->sym->addr_taken &&
		                       !n->sym->amp_taken)) /* never changed itself (mut: written through) */
			fputs(" const", o);
		fprintf(o, " v_%s = ", n->let.name);
		emit_arg(e, n->let.value);
		fputc(';', o);
		mark_unread(e, n->sym, n->let.name);
		fputc('\n', o);
		if (emit_prov) { /* -P: the arena it is declared in, and what it starts with */
			const char *a = decl_arena(e),
			           *c = prov_stmt(e, n->ty, strfmt(e, "gxr_prov_stack(%s)", a), strfmt(e, "v_%s", n->let.name),
			                          at(e, n->line));

			prov_declare(e, n->sym, a);
			prov_local(e, n->sym, strfmt(e, "v_%s", n->let.name), a, n->line);
			if (c) {
				indent(e);
				fprintf(o, "%s\n", c);
			}
		}
		return;
	case N_ASSIGN:
		emit_assign(e, n->bin.lhs, n->bin.op, n->bin.rhs, n->line);
		return;
	case N_INCDEC:
		emit_assign(e, n->unary.operand, n->unary.op, NULL, n->line);
		return;
	case N_IF:
		prep(e, n->if_.cond);
		if (n->if_.bind) /* tested, then read: once */
			hoist(e, n->if_.cond);
		indent(e);
		emit_if(e, n);
		fputc('\n', o);
		return;
	case N_FOR:
		emit_loop(e, n);
		return;
	case N_MATCH:
		emit_match(e, n);
		return;
	case N_RETURN:
		emit_return(e, n);
		return;
	case N_BREAK:
	case N_CONTINUE:
		run_defers(e, 1);
		indent(e);
		if (n->kind == N_BREAK && e->sw) { /* C's break would leave the switch */
			fprintf(o, "goto gxt_brk%d;\n", e->brk);
			e->brk_used = 1;
		} else {
			fputs(n->kind == N_BREAK ? "break;\n" : "continue;\n", o);
		}
		return;
	case N_POOL: {
		const char *name = tmpname(e);
		struct node *leave = node_new(e->a, N_CBLOCK, n->line, n->col), *s;
		struct dnode *d = ARENA_NEW(e->a, struct dnode);
		char buf[64];
		int k;

		indent(e);
		fputs("{\n", o);
		e->depth++;
		indent(e);
		fprintf(o, "struct gxr_arena %s;\n", name);
		indent(e);
		fprintf(o, "gxr_pool_enter(&%s);\n", name);
		if (emit_prov) /* -P: remembers a freed pool's chunks */
			k = snprintf(buf, sizeof buf, "gxr_prov_leave(&%s);", name);
		else
			k = snprintf(buf, sizeof buf, "gxr_pool_leave(&%s);", name);
		leave->raw.text = arena_strndup(e->a, buf, (size_t)k);
		leave->raw.name = "pool"; /* emitter-made: indented like the code around it */
		push_frame(e, 0);
		e->frames->pool = 1;
		e->frames->arena = name;
		d->stmt = leave; /* the first defer: runs last, after the block's own */
		e->frames->defers = d;
		for (s = n->pool_.body->block.stmts; s; s = s->next)
			emit_stmt(e, s);
		pop_frame(e);
		e->depth--;
		indent(e);
		fputs("}\n", o);
		return;
	}
	case N_GROUP:
		emit_group(e, n, NULL, NULL);
		return;
	case N_SELECT: /* with a default: no result */
		emit_select(e, n);
		return;
	case N_SPAWN:
		emit_spawn(e, n);
		return;
	case N_DEFER: {
		struct dnode *d = ARENA_NEW(e->a, struct dnode);

		d->stmt = n->defer_.body;
		d->next = e->frames->defers;
		e->frames->defers = d;
		return;
	}
	case N_PROP:
		lower_prop(e, n);
		return;
	case N_OR:
		lower_or(e, n, 0);
		return;
	case N_CBLOCK:
		if (n->raw.name)
			indent(e);
		fprintf(o, "%s\n", n->raw.text);
		return;
	case N_BLOCK:
		indent(e);
		emit_block(e, n);
		fputc('\n', o);
		return;
	case N_CALL:
		if (is_push(n)) {
			emit_push(e, n);
			return;
		}
		if (is_insert(n)) {
			emit_insert(e, n);
			return;
		}
		if (is_print_interp(n)) {
			emit_print_interp(e, n);
			return;
		}
		if (n->call.callee->sym && n->call.callee->sym->kind == SYM_BUILTIN &&
		    strncmp(n->call.callee->sym->name, "assert", 6) == 0) {
			emit_assert(e, n);
			return;
		}
		prep(e, n);
		indent(e);
		if (n->ty != &ty_void)
			fputs("(void)", o);
		emit_in(e, n, P_UNARY);
		fputs(";\n", o);
		return;
	default:
		break;
	}
	die("emit: unexpected statement at %d:%d", n->line, n->col);
}

/* ---- region values and their copies ----
 * A region value can point into an arena: strings, slices, and structs that
 * contain them. lift() and the copy-out on return deep-copy them. */

static int is_region(const struct type *t)
{
	const struct field *f;

	if (t == &ty_string || t->kind == TY_SLICE || t->kind == TY_MAP)
		return 1;
	if (t->kind == TY_OPTION && !is_ptropt(t))
		return is_region(t->elem);
	if (t->kind != TY_STRUCT && t->kind != TY_ENUM)
		return 0;
	for (f = t->fields; f; f = f->next)
		if (is_region(f->type))
			return 1;
	return 0;
}

static const char *cat2(struct emitter *e, const char *a, const char *b)
{
	size_t na = strlen(a), nb = strlen(b);
	char *s = arena_alloc(e->a, na + nb + 1);

	memcpy(s, a, na);
	memcpy(s + na, b, nb + 1);
	return s;
}

static const char *copy_sfx(struct emitter *e, const struct type *t)
{
	if (t == &ty_string)
		return "str";
	if (t->kind == TY_SLICE)
		return cat2(e, "a", slice_sfx(t));
	if (t->kind == TY_MAP)
		return cat2(e, "m", map_sfx(t));
	if (t->kind == TY_OPTION)
		return cat2(e, "o", t->cname + strlen("gxr_opt_"));
	return cat2(e, "s", t->cname + 4); /* structs and enums: after "gxs_" */
}

static void emit_kept(struct emitter *e, const struct type *t)
{
	fprintf(e->o, "static inline %s gxr_kept_%s(%s v, int line)\n{\n"
	              "\tstruct gxr_arena *const s = gxr_cur;\n"
	              "\tif (s->up)\n\t\tgxr_cur = s->up;\n"
	              "\tv = gxr_copy_%s(v, line);\n"
	              "\tgxr_cur = s;\n"
	              "\treturn v;\n}\n", t->cname, copy_sfx(e, t), t->cname, copy_sfx(e, t));
}

/* gxr_copy_X (deep copy into the current arena) and gxr_kept_X (into the
 * arena under the innermost pool) for every slice and region struct. */
static void emit_copies(struct emitter *e)
{
	FILE *o = e->o;
	struct type *t;
	struct field *f;
	int pass;

	for (pass = 0; pass < 2; pass++) { /* 0: declarations, 1: definitions */
		for (t = type_slice_first(); t; t = t->lnext) {
			fprintf(o, "static inline %s gxr_copy_%s(%s v, int line)%s\n",
			        t->cname, copy_sfx(e, t), t->cname, pass ? "" : ";");
			if (!pass)
				continue;
			fprintf(o, "{\n\t%s r = { NULL, 0, 0, NULL };\n", t->cname);
			if (is_region(t->elem))
				fputs("\tsize_t i;\n", o);
			fputs("\tr.a = gxr_pool_of(gxr_cur);\n"
			      "\tif (!v.len)\n\t\treturn r;\n"
			      "\tr.ptr = gxr_alloc(v.len * sizeof *r.ptr, line);\n"
			      "\tmemcpy(r.ptr, v.ptr, v.len * sizeof *r.ptr);\n", o);
			if (is_region(t->elem))
				fprintf(o, "\tfor (i = 0; i < v.len; i++)\n\t\tr.ptr[i] = gxr_copy_%s(r.ptr[i], line);\n",
				        copy_sfx(e, t->elem));
			fputs("\tr.len = r.cap = v.len;\n\treturn r;\n}\n", o);
		}
		for (t = type_wrapped_first(); t; t = t->wnext) { /* ?T values holding region data */
			if (t->kind != TY_OPTION || is_bareopt(t) || !is_region(t))
				continue;
			fprintf(o, "static inline %s gxr_copy_%s(%s v, int line)%s\n",
			        t->cname, copy_sfx(e, t), t->cname, pass ? "" : ";");
			if (pass)
				fprintf(o, "{\n\tif (v.ok)\n\t\tv.val = gxr_copy_%s(v.val, line);\n\treturn v;\n}\n",
				        copy_sfx(e, t->elem));
		}
		for (t = type_map_first(); t; t = t->mnext) {
			if (pass && t->slab && is_region(t->elem) && once(e, cat2(e, "gxr_vcopy_", copy_sfx(e, t->elem))))
				fprintf(o, "static void gxr_vcopy_%s(void *v, int line)\n{\n" /* a slab's values, in place */
				           "\t*(%s *)v = gxr_copy_%s(*(%s *)v, line);\n}\n",
				        copy_sfx(e, t->elem), ctype(e, t->elem), copy_sfx(e, t->elem), ctype(e, t->elem));
			fprintf(o, "static inline %s gxr_copy_%s(%s v, int line)%s\n",
			        t->cname, copy_sfx(e, t), t->cname, pass ? "" : ";");
			if (!pass)
				continue;
			if (t->slab) { /* the same slots and generations: its handles name the copy's entries */
				fprintf(o, "{\n\treturn gxr_slab_copy(&gxr_mk_%s, v, %s, line);\n}\n", map_sfx(t),
				        is_region(t->elem) ? cat2(e, "gxr_vcopy_", copy_sfx(e, t->elem)) : "NULL");
				continue;
			}
			fprintf(o, "{\n\t%s m = gxr_mapnew_%s(0, NULL, NULL, line);\n\tsize_t i;\n"
			           "\tfor (i = 0; i < v->n; i++)\n\t\tif (!v->dead[i])\n\t\t\tgxr_mapput_%s(m, ",
			        t->cname, map_sfx(t), map_sfx(t));
			if (t->key == &ty_string)
				fprintf(o, "gxr_copy_str(gxr_mapkey_%s(v, i), line), ", map_sfx(t));
			else
				fprintf(o, "gxr_mapkey_%s(v, i), ", map_sfx(t));
			if (is_region(t->elem))
				fprintf(o, "gxr_copy_%s(gxr_mapval_%s(v, i), line), line);\n", copy_sfx(e, t->elem), map_sfx(t));
			else
				fprintf(o, "gxr_mapval_%s(v, i), line);\n", map_sfx(t));
			fputs("\treturn m;\n}\n", o);
		}
		for (t = type_struct_first(); t; t = t->snext) {
			if (!is_region(t))
				continue;
			fprintf(o, "static inline %s gxr_copy_%s(%s v, int line)%s\n",
			        t->cname, copy_sfx(e, t), t->cname, pass ? "" : ";");
			if (!pass)
				continue;
			fputs("{\n", o);
			for (f = t->fields; f; f = f->next) {
				if (!is_region(f->type))
					continue;
				if (t->kind == TY_ENUM) /* only the live variant */
					fprintf(o, "\tif (v.tag == %s)\n\t\tv.u.v_%s = gxr_copy_%s(v.u.v_%s, line);\n",
					        tag_of(e, t, f->name), f->name, copy_sfx(e, f->type), f->name);
				else
					fprintf(o, "\tv.f_%s = gxr_copy_%s(v.f_%s, line);\n",
					        f->name, copy_sfx(e, f->type), f->name);
			}
			fputs("\treturn v;\n}\n", o);
		}
	}
	for (t = type_slice_first(); t; t = t->lnext)
		emit_kept(e, t);
	for (t = type_map_first(); t; t = t->mnext)
		emit_kept(e, t);
	for (t = type_wrapped_first(); t; t = t->wnext)
		if (t->kind == TY_OPTION && !is_bareopt(t) && is_region(t))
			emit_kept(e, t);
	for (t = type_struct_first(); t; t = t->snext)
		if (is_region(t))
			emit_kept(e, t);
}

/* ---- gxc -P: provenance checks ----
 * After a store, the stored value is walked: every pointer in it into a
 * live arena must point into the target's arena or one under it (an outer
 * pool, the function's entry arena, the global arena). The target's arena
 * is found by its address, or for a local by where it was declared. */

/* up: the structs and enums being asked about; one asked again inside its own
 * question (struct Node { next []Node }) adds nothing, as in tclass.c */
struct refpath {
	const struct type *t;
	const struct refpath *up;
};

/* Can a value of t point into an arena? (is_region, plus pointers, maps,
 * channels and function values' contexts). refs: only through what a map,
 * cell or channel stores as it is (it copies strings and slices in). */
static int has_ref_in(const struct type *t, int refs, const struct refpath *up)
{
	const struct field *f;
	struct refpath here;
	const struct refpath *u;

	if (t->kind == TY_STRUCT || t->kind == TY_ENUM)
		for (u = up; u; u = u->up)
			if (u->t == t)
				return 0;
	here.t = t;
	here.up = up;

	switch (t->kind) {
	case TY_STRING:
		return !refs;
	case TY_SLICE:
		return !refs || has_ref_in(t->elem, 1, &here);
	case TY_MAP:
	case TY_CHAN:
	case TY_PTR:
	case TY_FN:
	case TY_IFACE: /* the pointer it holds */
		return 1;
	case TY_OPTION:
		return is_ptropt(t) || has_ref_in(t->elem, refs, &here);
	case TY_RESULT: /* the error's message, at least */
		return !refs || (t->elem != &ty_void && has_ref_in(t->elem, 1, &here));
	case TY_STRUCT:
	case TY_ENUM:
		for (f = t->fields; f; f = f->next)
			if (has_ref_in(f->type, refs, &here))
				return 1;
		return 0;
	case TY_VOID: case TY_BOOL: case TY_INT: case TY_FLOAT: case TY_DEC: case TY_ID: case TY_CNAME:
	case TY_ERROR: case TY_NONE: case TY_PARAM:
		break;
	}
	return 0;
}

static int has_ref_(const struct type *t, int refs)
{
	return has_ref_in(t, refs, NULL);
}

static int has_ref(const struct type *t)
{
	return has_ref_(t, 0);
}

/* The C statement checking value v (an expression of type t, evaluated
 * once) stored into arena dst (evaluated once); NULL if t holds nothing.
 * refs: only what a map, cell or channel doesn't copy (gxr_provr_X). */
static const char *prov_stmt_(struct emitter *e, const struct type *t, int refs, const char *dst, const char *v,
                              const char *line)
{
	if (!has_ref_(t, refs))
		return NULL;
	switch (t->kind) {
	case TY_STRING:
		return strfmt(e, "gxr_prov_p(%s, %s.ptr, %s);", dst, v, line);
	case TY_FN:
		return strfmt(e, "gxr_prov_p(%s, %s.ctx, %s);", dst, v, line);
	case TY_IFACE: /* the pointer it holds, if it holds one (a T inside holds no arena pointer of its own) */
		return strfmt(e, "gxr_prov_p(%s, %s.vt->byval ? NULL : %s.d.p, %s);", dst, v, v, line);
	case TY_PTR:
	case TY_MAP:
	case TY_CHAN:
		return strfmt(e, "gxr_prov_p(%s, %s, %s);", dst, v, line);
	default:
		if (is_ptropt(t))
			return strfmt(e, "gxr_prov_p(%s, %s, %s);", dst, v, line);
		return strfmt(e, "gxr_prov%s_%s(%s, %s, %s);", refs ? "r" : "", copy_sfx(e, t), dst, v, line);
	}
}

static const char *prov_stmt(struct emitter *e, const struct type *t, const char *dst, const char *v,
                             const char *line)
{
	return prov_stmt_(e, t, 0, dst, v, line);
}

/* gxr_prov_X(dst, v, line) for slices, ?T, !T and structs and enums that
 * can point into arenas, and gxr_provr_X for what of them a map, cell or
 * channel stores as it is; gxr_prov_tail_X(dst, s, from, line) checks a
 * slice's elements from from on (after push, extend) against dst, the
 * arena of the slice itself: what a push writes in place, only that slice
 * and what is made from it later can see (gxr_used).
 * pass 0: the declarations, 1: the definitions. */
static void emit_provs(struct emitter *e, int pass)
{
	FILE *o = e->o;
	struct type *t;
	struct field *f;
	const char *s, *pre;
	int refs;

	for (refs = 0; refs < 2; refs++) {
		pre = refs ? "gxr_provr_" : "gxr_prov_";
		for (t = type_slice_first(); t; t = t->lnext) {
			if (!has_ref_(t, refs))
				continue;
			fprintf(o, "static inline void %s%s(const struct gxr_arena *dst, %s v, int line)%s\n", pre,
			        copy_sfx(e, t), t->cname, pass ? "" : ";");
			if (pass) {
				s = prov_stmt_(e, t->elem, refs, "dst", "v.ptr[i]", "line");
				fprintf(o, "{\n%s", s ? "\tsize_t i;\n" : "");
				if (!refs)
					fputs("\tgxr_prov_p(dst, v.ptr, line);\n", o);
				if (s)
					fprintf(o, "\tfor (i = 0; i < v.len; i++)\n\t\t%s\n", s);
				fputs("}\n", o);
			}
			if (refs || !has_ref(t->elem))
				continue;
			fprintf(o, "static inline void gxr_prov_tail_%s(const struct gxr_arena *dst, const %s *s, size_t from, "
			           "int line)%s\n", slice_sfx(t), t->cname, pass ? "" : ";");
			if (pass)
				fprintf(o, "{\n\tsize_t i;\n\tfor (i = from; i < s->len; i++)\n\t\t%s\n}\n",
				        prov_stmt(e, t->elem, "dst", "s->ptr[i]", "line"));
		}
		for (t = type_wrapped_first(); t; t = t->wnext) {
			const char *err;

			if (is_ptropt(t) || !has_ref_(t, refs))
				continue;
			fprintf(o, "static inline void %s%s(const struct gxr_arena *dst, %s v, int line)%s\n", pre,
			        copy_sfx(e, t), t->cname, pass ? "" : ";");
			if (!pass)
				continue;
			s = t->elem != &ty_void ? prov_stmt_(e, t->elem, refs, "dst", "v.val", "line") : NULL;
			err = t->kind == TY_RESULT ? prov_stmt_(e, type_error_value(e->a), refs, "dst", "v.err", "line") : NULL;
			if (!err)
				fprintf(o, "{\n\tif (v.ok)\n\t\t%s\n}\n", s);
			else /* !T: the value, or the error */
				fprintf(o, "{\n\tif (v.ok) {\n\t\t%s\n\t} else {\n\t\t%s\n\t}\n}\n", s ? s : "(void)0;", err);
		}
		for (t = type_struct_first(); t; t = t->snext) {
			if (!has_ref_(t, refs))
				continue;
			fprintf(o, "static inline void %s%s(const struct gxr_arena *dst, %s v, int line)%s\n", pre,
			        copy_sfx(e, t), t->cname, pass ? "" : ";");
			if (!pass)
				continue;
			fputs("{\n", o);
			for (f = t->fields; f; f = f->next) {
				if (!has_ref_(f->type, refs))
					continue;
				if (t->kind == TY_ENUM) /* only the live variant */
					fprintf(o, "\tif (v.tag == %s)\n\t\t%s\n", tag_of(e, t, f->name),
					        prov_stmt_(e, f->type, refs, "dst", strfmt(e, "v.u.v_%s", f->name), "line"));
				else
					fprintf(o, "\t%s\n",
					        prov_stmt_(e, f->type, refs, "dst", strfmt(e, "v.f_%s", f->name), "line"));
			}
			fputs("}\n", o);
		}
	}
}

/* The arena a local declared here is in, as a C expression: the innermost
 * pool's, else the function's entry arena. */
static const char *decl_arena(struct emitter *e)
{
	const struct dframe *f;

	for (f = e->frames; f; f = f->up)
		if (f->pool)
			return cat2(e, "&", f->arena);
	return e->fa ? "gxt_fa" : "gxr_cur"; /* without pools gxr_cur stays the entry arena */
}

/* -P: a local whose address is taken (v, its C name, declared in arena)
 * goes on the thread's list of them, and off it where its scope ends */
static void prov_local(struct emitter *e, const struct sym *sym, const char *v, const char *arena, int line)
{
	const char *name;
	struct node *pop;
	struct dnode *d;

	if (!emit_prov || !sym || !sym->addr_taken)
		return;
	name = tmpname(e);
	indent(e);
	fprintf(e->o, "struct gxr_prov_local %s; gxr_prov_push(&%s, &%s, sizeof %s, %s);\n", name, name, v, v, arena);
	pop = node_new(e->a, N_CBLOCK, line, 0);
	pop->raw.text = strfmt(e, "*gxr_prov_locals() = %s.up;", name);
	pop->raw.name = "pool"; /* emitter-made: indented like the code around it */
	d = ARENA_NEW(e->a, struct dnode);
	d->stmt = pop;
	d->next = e->frames->defers;
	e->frames->defers = d;
}

static void prov_declare(struct emitter *e, const struct sym *sym, const char *arena)
{
	struct pdecl *d;

	if (!emit_prov || !sym)
		return;
	d = ARENA_NEW(e->a, struct pdecl);
	d->sym = sym;
	d->arena = arena;
	d->next = e->pdecls;
	e->pdecls = d;
}

/* The arena a target stored into lives in when its address can't tell (a
 * local, or a field of one, on the stack); "NULL" when the path goes
 * through a pointer or a slice's elements (the address tells) */
static const char *prov_fallback(const struct emitter *e, const struct node *x)
{
	const struct pdecl *d;

	while (x->kind == N_FIELD && x->field.base->ty->kind != TY_PTR)
		x = x->field.base;
	if (x->kind != N_IDENT || !x->sym)
		return "NULL";
	for (d = e->pdecls; d; d = d->next)
		if (d->sym == x->sym)
			return strfmt((struct emitter *)e, "gxr_prov_stack(%s)", d->arena);
	return "NULL";
}

/* After target = v: check what target now holds */
static void prov_store(struct emitter *e, const struct node *target, const struct type *t, const char *fb, int line)
{
	FILE *o = e->o;
	const char *p, *s;

	if (!emit_prov || !has_ref(t))
		return;
	p = tmpname(e);
	s = prov_stmt(e, t, strfmt(e, "gxr_prov_dst(%s, %s, %s)", p, fb, at(e, line)), strfmt(e, "(*%s)", p),
	              at(e, line));
	indent(e);
	fprintf(o, "{ %s const *const %s = &", ctype(e, t), p);
	emit_in(e, target, P_UNARY);
	fprintf(o, "; %s }\n", s);
}

/* gxr_eq_S: field-wise == for every struct whose fields all compare
 * (dependencies first, so nested structs' helpers already exist). */
static void emit_eqs(struct emitter *e)
{
	FILE *o = e->o;
	struct type *t;
	struct field *f;

	for (t = type_struct_first(); t; t = t->snext) {
		if (!type_comparable(t))
			continue;
		if (t->kind == TY_ENUM) { /* same variant, then its payload */
			fprintf(o, "static inline bool gxr_eq_%s(%s a, %s b)\n{\n\tif (a.tag != b.tag)\n\t\treturn false;\n",
			        t->cname, t->cname, t->cname);
			for (f = t->fields; f; f = f->next)
				if (f->type != &ty_void)
					fprintf(o, "\tif (a.tag == %s)\n\t\treturn gxr_eq_%s(a.u.v_%s, b.u.v_%s);\n",
					        tag_of(e, t, f->name), f->type->cname, f->name, f->name);
			fputs("\treturn true;\n}\n", o);
			continue;
		}
		fprintf(o, "static inline bool gxr_eq_%s(%s a, %s b)\n{\n\treturn ", t->cname, t->cname, t->cname);
		for (f = t->fields; f; f = f->next) {
			if (f != t->fields)
				fputs(" && ", o);
			if (f->type == &ty_string)
				fprintf(o, "gxr_str_eq(a.f_%s, b.f_%s)", f->name, f->name);
			else if (f->type->kind == TY_STRUCT || f->type->kind == TY_ENUM || f->type->kind == TY_FN)
				fprintf(o, "gxr_eq_%s(a.f_%s, b.f_%s)", f->type->cname, f->name, f->name);
			else if (f->type == &ty_decimal)
				fprintf(o, "gxr_dec_cmp(a.f_%s, b.f_%s) == 0", f->name, f->name);
			else
				fprintf(o, "a.f_%s == b.f_%s", f->name, f->name);
		}
		fputs(";\n}\n", o);
	}
}

static int has_pool(const struct node *n);

static int any_pool(const struct node *n)
{
	for (; n; n = n->next)
		if (has_pool(n))
			return 1;
	return 0;
}

/* Does this subtree contain a pool block (statements, or blocks inside or { })? */
static int has_pool(const struct node *n)
{
	if (!n)
		return 0;
	switch (n->kind) {
	case N_POOL:
		return 1;
	case N_GROUP:
		return has_pool(n->pool_.body);
	case N_SPAWN:
		return has_pool(n->defer_.body);
	case N_BLOCK:
		return any_pool(n->block.stmts);
	case N_IF:
		return has_pool(n->if_.cond) || has_pool(n->if_.then) || has_pool(n->if_.els);
	case N_FOR:
		return has_pool(n->for_.cond) || has_pool(n->for_.lo) || has_pool(n->for_.hi) ||
		       has_pool(n->for_.body) || has_pool(n->for_.coll);
	case N_DEFER:
		return has_pool(n->defer_.body);
	case N_MATCH:
	case N_SELECT:
		return has_pool(n->match.expr) || any_pool(n->match.arms);
	case N_ARM:
		return has_pool(n->arm.body);
	case N_LET:
		return has_pool(n->let.value);
	case N_RETURN:
		return has_pool(n->return_.value);
	case N_ASSIGN:
	case N_BINARY:
		return has_pool(n->bin.lhs) || has_pool(n->bin.rhs);
	case N_INCDEC:
	case N_UNARY:
	case N_PROP:
	case N_WRAP:
	case N_PCAST:
		return has_pool(n->unary.operand);
	case N_CALL:
		return has_pool(n->call.callee) || any_pool(n->call.args);
	case N_INDEX:
		return has_pool(n->index.base) || has_pool(n->index.index);
	case N_SLICE:
		return has_pool(n->slice.base) || has_pool(n->slice.lo) || has_pool(n->slice.hi);
	case N_FIELD:
		return has_pool(n->field.base);
	case N_INTERP:
		return any_pool(n->interp.parts);
	case N_FMT:
		return has_pool(n->fmt.expr);
	case N_COND:
		return has_pool(n->if_.cond) || has_pool(n->if_.then) || has_pool(n->if_.els);
	case N_FINIT:
		return has_pool(n->finit.value);
	case N_SLIT:
		return any_pool(n->slit.inits);
	case N_ALIT:
		return any_pool(n->alit.elems);
	case N_MLIT:
		return any_pool(n->mlit.keys) || any_pool(n->mlit.vals);
	case N_OR:
		return has_pool(n->or_.expr) || has_pool(n->or_.block);
	default:
		return 0;
	}
}

/* GXC_RESTRICT=1 (a measurement only): a mut pointer
 * parameter is emitted restrict. Unsound until exclusivity
 * (SPEC 9.10): two parameters may still reach the same memory. */
static int restrict_mut(const struct node *fn, const struct node *p)
{
	static int on = -1;

	if (on < 0)
		on = getenv("GXC_RESTRICT") != NULL;
	return on && fn->fn.marks && p->param.is_mut && p->ty && p->ty->kind == TY_PTR;
}

/* ---- declarations ---- */

static void emit_sig(struct emitter *e, const struct node *fn)
{
	FILE *o = e->o;
	const struct node *p;

	/* one translation unit: only C functions and main are external. inline:
	 * cc's higher size limit for inlining, so that a small function's run-time
	 * checks (overflow, bounds) don't keep it out of line (spectral norm: 3x) */
	fputs("static inline ", o);
	emit_type(e, fn->ty);
	fputc(' ', o);
	emit_fn_name(e, fn);
	fputc('(', o);
	if (fn->fn.recv) {
		emit_type(e, fn->fn.recv->ty);
		if (restrict_mut(fn, fn->fn.recv))
			fputs(" restrict", o);
		fprintf(o, (fn->fn.recv->param.scratch && fn->fn.recv->sym && (fn->fn.recv->sym->modified || fn->fn.recv->sym->reassigned || fn->fn.recv->sym->amp_taken)) ? " v_%s" : " const v_%s", fn->fn.recv->param.name);
	} else if (!fn->fn.params) {
		fputs("void", o);
	}
	for (p = fn->fn.params; p; p = p->next) {
		if (p != fn->fn.params || fn->fn.recv)
			fputs(", ", o);
		emit_type(e, p->ty);
		if (restrict_mut(fn, p))
			fputs(" restrict", o);
		fprintf(o, p->param.is_mut || (p->param.scratch && p->sym && (p->sym->modified || p->sym->reassigned || p->sym->amp_taken)) ? " v_%s" : " const v_%s", p->param.name);
	}
	fputc(')', o);
}

/* fn C.NAME(...) { }: C's NAME switches to the global arena (C may call it
 * from anywhere, even while a pool is open), then runs the body gxb_NAME. */
static void emit_cfn_sig(struct emitter *e, const struct node *fn)
{
	FILE *o = e->o;
	const struct node *p;

	emit_type(e, fn->ty);
	fprintf(o, " %s(", fn->fn.name);
	if (!fn->fn.params)
		fputs("void", o);
	for (p = fn->fn.params; p; p = p->next) {
		if (p != fn->fn.params)
			fputs(", ", o);
		emit_type(e, p->ty);
		fprintf(o, " v_%s", p->param.name);
	}
	fputc(')', o);
}

/* a blocks C function: its arguments and result in a struct, a thunk that
 * makes the call (on the pool's thread) and gxb_NAME_blk, which the task
 * calls: the same parameters and result as the C function, as G declared them */
static void emit_blocking_wrapper(struct emitter *e, const struct node *fn)
{
	FILE *o = e->o;
	const struct node *p;
	int i, ptrptr, cast = fn->ty != &ty_void && fn->ty->kind != TY_CNAME;

	fprintf(o, "struct gxb_%s_args {\n", fn->fn.name);
	for (p = fn->fn.params, i = 0; p; p = p->next, i++) {
		fputc('\t', o);
		emit_type(e, p->ty);
		fprintf(o, " a%d;\n", i);
	}
	if (!fn->fn.params)
		fputs("\tchar none;\n", o);
	if (fn->ty != &ty_void) {
		fputc('\t', o);
		emit_type(e, fn->ty);
		fputs(" r;\n", o);
	}
	fprintf(o, "};\nstatic void gxb_%s_thunk(void *p)\n{\n\tstruct gxb_%s_args *a = p;\n\t(void)a;\n\t", fn->fn.name, fn->fn.name);
	if (fn->ty != &ty_void)
		fputs("a->r = ", o);
	if (cast) {
		fputs("(", o);
		emit_type(e, fn->ty);
		fputc(')', o);
	}
	fprintf(o, "%s(", fn->fn.name);
	for (p = fn->fn.params, i = 0; p; p = p->next, i++) {
		const struct type *t = is_ptropt(p->ty) ? p->ty->elem : p->ty;

		ptrptr = t && t->kind == TY_PTR && (t->elem->kind == TY_PTR || is_ptropt(t->elem));
		if (i)
			fputs(", ", o);
		fprintf(o, "%sa->a%d", ptrptr ? "(void *)" : "", i);
	}
	fputs(");\n}\n", o);
	fputs("static ", o);
	emit_type(e, fn->ty);
	fprintf(o, " gxb_%s_blk(", fn->fn.name);
	for (p = fn->fn.params, i = 0; p; p = p->next, i++) {
		if (i)
			fputs(", ", o);
		emit_type(e, p->ty);
		fprintf(o, " a%d", i);
	}
	fputs(fn->fn.params ? ", int line)\n{\n" : "int line)\n{\n", o);
	fprintf(o, "\tstruct gxb_%s_args a;\n", fn->fn.name);
	for (p = fn->fn.params, i = 0; p; p = p->next, i++)
		fprintf(o, "\ta.a%d = a%d;\n", i, i);
	fprintf(o, "\tgxr_blocking_run(gxb_%s_thunk, &a, line);\n", fn->fn.name);
	if (fn->ty != &ty_void)
		fputs("\treturn a.r;\n", o);
	fputs("}\n", o);
}

static void emit_cfn(struct emitter *e, const struct node *fn)
{
	FILE *o = e->o;
	const struct node *p;

	emit_cfn_sig(e, fn);
	fputs("\n{\n\tstruct gxr_arena *const gxt_ce = gxr_cur;\n", o);
	if (fn->ty != &ty_void) {
		fputc('\t', o);
		emit_type(e, fn->ty);
		fputs(" gxt_r;\n", o);
	}
	fprintf(o, "\tgxr_cur = &gxr_global;\n\t%sgxb_%s(", fn->ty != &ty_void ? "gxt_r = " : "", fn->fn.name);
	for (p = fn->fn.params; p; p = p->next)
		fprintf(o, "%sv_%s", p == fn->fn.params ? "" : ", ", p->param.name);
	fputs(");\n\tgxr_cur = gxt_ce;\n", o);
	if (fn->ty != &ty_void)
		fputs("\treturn gxt_r;\n", o);
	fputs("}\n", o);
}

static void emit_fn(struct emitter *e, struct node *fn)
{
	FILE *o = e->o;
	struct node *p, *s;

	line_dir(e, fn->line);
	emit_sig(e, fn);
	fputs("\n{\n", o);
	e->ret = fn->ty;
	e->fa = has_pool(fn->fn.body);
	e->depth = 1;
	if (fn->fn.recv && (!fn->fn.recv->sym || fn->fn.recv->sym->reads <= 0))
		fprintf(o, "\t(void)v_%s;\n", fn->fn.recv->param.name);
	for (p = fn->fn.params; p; p = p->next)
		if (!p->sym || p->sym->reads <= 0)
			fprintf(o, "\t(void)v_%s;\n", p->param.name);
	if (e->fa)
		fputs("\tstruct gxr_arena *const gxt_fa = gxr_cur; (void)gxt_fa;\n", o);
	if (emit_prov && has_ref(fn->ty)) /* -P: the locals older than this call, which it may return */
		fputs("\tstruct gxr_prov_local *const gxt_pf = *gxr_prov_locals(); (void)gxt_pf;\n", o);
	e->pdecls = NULL; /* -P: parameters are the entry arena's */
	if (fn->fn.recv)
		prov_declare(e, fn->fn.recv->sym, e->fa ? "gxt_fa" : "gxr_cur");
	for (p = fn->fn.params; p; p = p->next)
		prov_declare(e, p->sym, e->fa ? "gxt_fa" : "gxr_cur");
	push_frame(e, 0);
	if (fn->fn.nowait && check_uses_tasks()) { /* the backstop (a no-op unless GXR_CHECK_NOWAIT) */
		fputs("\tgxr_nowait_enter();\n", o);
		e->frames->defers = raw_defer(e, fn, "gxr_nowait_leave();");
	}
	if (fn->fn.recv && fn->fn.recv->sym)
		prov_local(e, fn->fn.recv->sym, strfmt(e, "v_%s", fn->fn.recv->param.name), e->fa ? "gxt_fa" : "gxr_cur", fn->line);
	for (p = fn->fn.params; p; p = p->next)
		if (p->sym)
			prov_local(e, p->sym, strfmt(e, "v_%s", p->param.name), e->fa ? "gxt_fa" : "gxr_cur", fn->line);
	for (s = fn->fn.body->block.stmts; s; s = s->next)
		emit_stmt(e, s);
	pop_frame(e); /* the function body */
	if (fn->ty->kind == TY_RESULT && fn->ty->elem == &ty_void)
		fprintf(o, "\treturn (%s){ .ok = true };\n", fn->ty->cname); /* fell off the end */
	else if (fn->ty != &ty_void) {
		/* never reached (the checker proved every path returns or panics), but tcc doesn't take a
		 * _Noreturn call as the end of a path, and -Wall -Werror refuses "might return no value" */
		fputs("#ifdef __TINYC__\n\t{\n\t\tstatic ", o);
		emit_type(e, fn->ty);
		fputs(" gxt_never;\n\t\treturn gxt_never;\n\t}\n#endif\n", o);
	}
	e->depth = 0;
	fputs("}\n", o);
}

/* enum E -> struct gxs_E { uint32_t tag; union { payload v_V; ... } u; } */
static void emit_enum_def(struct emitter *e, const struct type *t)
{
	const struct field *f;
	int payloads = 0;

	for (f = t->fields; f; f = f->next)
		payloads += f->type != &ty_void;
	fputs("enum {", e->o);
	for (f = t->fields; f; f = f->next)
		fprintf(e->o, " %s%s", tag_of(e, t, f->name), f->next ? "," : " };\n");
	fprintf(e->o, "struct %s { uint32_t tag;", t->cname);
	if (payloads) {
		fputs(" union {", e->o);
		for (f = t->fields; f; f = f->next)
			if (f->type != &ty_void)
				fprintf(e->o, " %s v_%s;", f->type->cname, f->name);
		fputs(" } u;", e->o);
	}
	fputs(" };\n", e->o);
}

/* Forward typedefs first (pointer fields in any order, self-reference),
 * then definitions with by-value dependencies first. */
static void mark_boolbytes(struct type *t);
static int emit_cstruct_checks(struct emitter *e, const struct node *n);

static void emit_structs(struct emitter *e)
{
	FILE *o = e->o;
	struct type *t;

	/* every aggregate is a named struct, declared before any is defined */
	for (t = type_struct_first(); t; t = t->snext)
		fprintf(o, "typedef struct %s %s;\n", t->cname, t->cname);
	{
		struct type *const *its;
		int n, k;

		its = check_ifaces(&n);
		for (k = 0; k < n; k++)
			fprintf(o, "typedef struct %s %s;\n", its[k]->cname, its[k]->cname);
	}
	for (t = type_wrapped_first(); t; t = t->wnext)
		if (!is_bareopt(t))
			fprintf(o, "typedef struct %s %s;\n", t->cname, t->cname);
	for (t = type_slice_first(); t; t = t->lnext)
		fprintf(o, "typedef struct %s %s;\n", t->cname, t->cname);
	for (t = type_map_first(); t; t = t->mnext)
		fprintf(o, "typedef struct gxr_map *%s;\n", t->cname);
	for (t = type_chan_first(); t; t = t->cnext)
		fprintf(o, "typedef struct gxr_chan *%s;\n", t->cname);
	emit_fn_types(e);
	emit_iface_types(e);
	/* slices hold pointers: their elements need only be declared */
	for (t = type_slice_first(); t; t = t->lnext)
		fprintf(o, "struct %s { %s *ptr; size_t len; size_t cap; struct gxr_arena *a; };\n", t->cname,
		        ctype(e, t->elem)); /* a: the pool its storage is in (NULL: not a pool) */
	/* the rest contain their parts by value: dependencies first */
	for (t = type_struct_first(); t; t = t->snext)
		if (t->kind == TY_ENUM) {
			const struct field *f;

			for (f = t->fields; f; f = f->next)
				if (f->type != &ty_void)
					mark_boolbytes(f->type);
		}
	for (t = type_struct_first(); t; t = t->snext)
		emit_def(e, t);
	for (t = type_wrapped_first(); t; t = t->wnext)
		emit_def(e, t);
	for (t = type_slice_first(); t; t = t->lnext)
		emit_slice_ops(e, t);
	emit_owns(e, 0);
	emit_osizes(e, 0);
	if (emit_prov)
		emit_provs(e, 0);
	for (t = type_map_first(); t; t = t->mnext) {
		emit_map_ops(e, t);
		emit_map_get(e, t);
	}
	for (t = type_chan_first(); t; t = t->cnext)
		emit_chan_ops(e, t);
	for (t = type_slice_first(); t; t = t->lnext)
		if (t->sort)
			emit_sort(e, t);
	for (t = type_twin_first(); t; t = t->tnext)
		if (t->sort)
			emit_sort(e, t);
	emit_owns(e, 1);
	emit_osizes(e, 1);
	emit_copies(e);
	emit_fn_helpers(e);
	emit_iface_helpers(e);
	emit_eqs(e);
	if (emit_prov)
		emit_provs(e, 1);
}

/* Contained by value (so defined first): structs, enums, !T, ?T other than ?&T. */
static int by_value(const struct type *t)
{
	return t->kind == TY_STRUCT || t->kind == TY_ENUM || t->kind == TY_RESULT ||
	       (t->kind == TY_OPTION && !is_bareopt(t));
}

/* The option or result that is emitted for t: a twin (?nowait fn(), ?fn(mut &T)
 * in a field) has its C type, so defining both would define it twice */
static struct type *emitted_wrap(struct type *t)
{
	return (t->kind == TY_OPTION || t->kind == TY_RESULT) && t->fbase ? t->fbase : t;
}

/* t is held by value in an enum variant's payload: its bools become bytes
 * (types.h boolbytes) */
static void mark_boolbytes(struct type *t)
{
	const struct field *f;

	t = emitted_wrap(t);
	if (t->boolbytes)
		return;
	if (t->kind == TY_OPTION && !is_bareopt(t)) {
		t->boolbytes = 1;
		mark_boolbytes(t->elem);
	} else if (t->kind == TY_STRUCT) {
		t->boolbytes = 1;
		for (f = t->fields; f; f = f->next)
			mark_boolbytes(f->type);
	}
	/* (an enum held by value: its own payloads are marked as every enum's are) */
}

/* a bool where the type's bools are bytes */
static void emit_ftype(struct emitter *e, const struct type *owner, struct type *t)
{
	if (owner->boolbytes && t == &ty_bool)
		fputs("uint8_t", e->o);
	else
		emit_type(e, t);
}

/* The definition of a struct, enum, !T or ?T, after those it contains. */
static void emit_def(struct emitter *e, struct type *t)
{
	FILE *o = e->o;
	const struct field *f;

	t = emitted_wrap(t);
	if (!by_value(t) || t->edone)
		return;
	t->edone = 1;
	if (t->kind == TY_RESULT || t->kind == TY_OPTION) {
		if (t->elem != &ty_void)
			emit_def(e, t->elem);
		if (t->kind == TY_RESULT)
			emit_def(e, type_error_value(e->a));
		fprintf(o, "struct %s { %s ok;", t->cname, t->boolbytes ? "uint8_t" : "bool");
		if (t->elem != &ty_void) {
			fputc(' ', o);
			emit_ftype(e, t, t->elem);
			fputs(" val;", o);
		}
		fputs(t->kind == TY_RESULT ? " gxs_Error err; };\n" : " };\n", o);
		return;
	}
	for (f = t->fields; f; f = f->next)
		emit_def(e, f->type);
	if (t->kind == TY_ENUM) {
		emit_enum_def(e, t);
		return;
	}
	fprintf(o, "struct %s {", t->cname);
	for (f = t->fields; f; f = f->next) {
		fputc(' ', o);
		emit_ftype(e, t, f->type);
		fprintf(o, " f_%s;", f->name);
	}
	fputs(" };\n", o);
}

/* fn(A, B) R -> struct gxr_fn_N { R (*code)(void *, A, B); void *ctx; }:
 * the code and its context, passed first. Only pointers, so the parameter
 * types need only be declared; the helpers that pass them by value come
 * with emit_fn_helpers. */
static void emit_fn_types(struct emitter *e)
{
	FILE *o = e->o;
	const struct type *t;
	int i;

	for (t = type_fn_first(); t; t = t->fnext) {
		fprintf(o, "typedef struct %s { ", t->cname);
		emit_type(e, t->elem);
		fputs(" (*code)(void *", o);
		for (i = 0; i < t->nparams; i++) {
			fputs(", ", o);
			emit_type(e, t->params[i]);
		}
		fprintf(o, "); void *ctx; } %s;\n", t->cname);
	}
}

/* ---- interfaces ----
 * interface I: struct gxs_I { union { void *p; uint64_t w[2]; } d; const
 * struct gxv_I *vt; }: a &T (d.p), or a small T copied into d, and T's
 * table: struct gxv_I holds a function per method, taking a pointer to the
 * T first (a method's bound thunk, gxfb_), and byval (the T is in d).
 * gxi_I_m(w, args) calls method m through w; gxv_I_T (pointer) and
 * gxv_I_T_v (value) are T's tables for I; gxv_mk_I_T(v) makes a value
 * holding v. */

static const char *iface_table_(struct emitter *e, const struct type *t, const struct type *it, int byval)
{
	return cat2(e, cat2(e, cat2(e, "gxv_", type_mangle(e->a, it)), cat2(e, "_", type_mangle(e->a, t))),
	            byval ? "_v" : "");
}

static const char *iface_table(struct emitter *e, const struct type *t, const struct type *it)
{
	return iface_table_(e, t, it, 0);
}

static void emit_iface_types(struct emitter *e)
{
	FILE *o = e->o;
	struct type *const *its;
	const struct field *f;
	int n, k, i;

	its = check_ifaces(&n);
	for (k = 0; k < n; k++) /* declared with the other aggregates (emit_structs) */
		fprintf(o, "struct gxv_%s;\nstruct %s { union { void *p; uint64_t w[2]; } d; const struct gxv_%s *vt; };\n",
		        type_mangle(e->a, its[k]), its[k]->cname, type_mangle(e->a, its[k]));
	for (k = 0; k < n; k++) { /* the methods take and return by value: declared types suffice */
		fprintf(o, "struct gxv_%s {", type_mangle(e->a, its[k]));
		for (f = its[k]->fields; f; f = f->next) {
			fputc(' ', o);
			emit_type(e, f->type->elem);
			fprintf(o, " (*m_%s)(void *", f->name);
			for (i = 0; i < f->type->nparams; i++) {
				fputs(", ", o);
				emit_type(e, f->type->params[i]);
			}
			fputs(");", o);
		}
		fputs(" int byval; };\n", o);
	}
}

static void emit_iface_helpers(struct emitter *e)
{
	FILE *o = e->o;
	struct type *const *its;
	const struct field *f;
	int n, k, i;

	its = check_ifaces(&n);
	for (k = 0; k < n; k++) {
		/* the whole program is known: an interface only pointers (or only
		 * values) become passes that without asking the table */
		const struct ifimpl *m;
		int byval = 0, byptr = 0;
		const char *ctx;

		for (m = check_ifimpls(); m; m = m->next)
			if (m->iface == its[k]) {
				byval |= m->byval;
				byptr |= !m->byval;
			}
		ctx = byval && byptr ? "w.vt->byval ? (void *)&w.d : w.d.p" : byval ? "(void *)&w.d" : "w.d.p";
		for (f = its[k]->fields; f; f = f->next) {
			fputs("static inline ", o);
			emit_type(e, f->type->elem);
			fprintf(o, " gxi_%s_%s(%s w", type_mangle(e->a, its[k]), f->name, its[k]->cname);
			for (i = 0; i < f->type->nparams; i++) {
				fputs(", ", o);
				emit_type(e, f->type->params[i]);
				fprintf(o, " a%d", i);
			}
			fprintf(o, ") { %sw.vt->m_%s(%s", f->type->elem == &ty_void ? "" : "return ", f->name, ctx);
			for (i = 0; i < f->type->nparams; i++)
				fprintf(o, ", a%d", i);
			fputs("); }\n", o);
		}
	}
}

static void emit_iface_tables(struct emitter *e)
{
	FILE *o = e->o;
	const struct ifimpl *m;
	const struct field *f;
	int i;

	for (m = check_ifimpls(); m; m = m->next) {
		const char *tab = iface_table_(e, m->t, m->iface, m->byval);

		fprintf(o, "static const struct gxv_%s %s = {", type_mangle(e->a, m->iface), tab);
		for (f = m->iface->fields, i = 0; f; f = f->next, i++)
			fprintf(o, " gxfb_%s,", fn_cname(e, m->ms[i]->decl));
		fprintf(o, " %d };\n", m->byval);
		if (m->byval) { /* a T inside the value: copied in, the rest zero */
			fprintf(o, "_Static_assert(sizeof(%s) <= 2 * sizeof(uint64_t), \"%s held in an interface value\");\n",
			        m->t->cname, m->t->name);
			fprintf(o, "static inline %s gxv_mk_%s(%s v) { %s w; memset(&w, 0, sizeof w); "
			           "memcpy(&w.d, &v, sizeof v); w.vt = &%s; return w; }\n",
			        m->iface->cname, tab + 4, m->t->cname, m->iface->cname, tab);
		}
	}
}

/* per function type: gxr_call_N(f, args) calls f, gxr_eq_N(a, b) compares */
static void emit_fn_helpers(struct emitter *e)
{
	FILE *o = e->o;
	const struct type *t;
	int i;

	for (t = type_fn_first(); t; t = t->fnext) {
		fputs("static inline ", o);
		emit_type(e, t->elem);
		fprintf(o, " gxr_call_%s(%s f", t->cname, t->cname);
		for (i = 0; i < t->nparams; i++) {
			fputs(", ", o);
			emit_type(e, t->params[i]);
			fprintf(o, " a%d", i);
		}
		fprintf(o, ") { %sf.code(f.ctx", t->elem == &ty_void ? "" : "return ");
		for (i = 0; i < t->nparams; i++)
			fprintf(o, ", a%d", i);
		fputs("); }\n", o);
		fprintf(o, "static inline bool gxr_eq_%s(%s a, %s b) { return a.code == b.code && a.ctx == b.ctx; }\n",
		        t->cname, t->cname, t->cname);
	}
}

/* The type of the parameter bind fixes: a method's receiver, or the first. */
static const struct type *bound_param(const struct node *fn)
{
	return fn->fn.recv ? fn->fn.recv->ty : fn->fn.params->ty;
}

/* A pointer is the context itself; any other value is boxed in the arena. */
static int bound_by_ptr(const struct node *fn)
{
	const struct type *t = bound_param(fn);

	return t->kind == TY_PTR || is_ptropt(t);
}

/* gxfb_NAME(ctx, rest): NAME with its first parameter from ctx (and
 * gxfv_NAME, which boxes that parameter when it isn't a pointer) */
static void emit_bound_thunk(struct emitter *e, const struct node *fn)
{
	FILE *o = e->o;
	const struct node *p, *rest = fn->fn.recv ? fn->fn.params : fn->fn.params->next;
	const char *name = fn_cname(e, fn), *pt = ctype(e, bound_param(fn));
	int ptr = bound_by_ptr(fn);

	if (!ptr)
		fprintf(o, "static void *gxfv_%s(%s v, int line) { %s *p = gxr_alloc(sizeof *p, line); *p = v; return p; }\n",
		        name, pt, pt);
	fputs("static ", o);
	emit_type(e, fn->ty);
	fprintf(o, " gxfb_%s(void *gxt_c", name);
	for (p = rest; p; p = p->next) {
		fputs(", ", o);
		emit_type(e, p->ty);
		fprintf(o, " v_%s", p->param.name);
	}
	fputs(") { ", o);
	if (!ptr) /* gxt_c may be an interface value's own words: copied out, not read through a pointer of another type */
		fprintf(o, "%s gxt_v; memcpy(&gxt_v, gxt_c, sizeof gxt_v); ", pt);
	fprintf(o, "%s%s(", fn->ty == &ty_void ? "" : "return ", name);
	if (ptr)
		fprintf(o, "(%s)gxt_c", pt);
	else
		fputs("gxt_v", o);
	for (p = rest; p; p = p->next)
		fprintf(o, ", v_%s", p->param.name);
	fputs("); }\n", o);
}

/* the thunk of a function used as a value: gxf_NAME(ctx, args) calls NAME(args) */
static void emit_thunk(struct emitter *e, const struct node *fn)
{
	FILE *o = e->o;
	const struct node *p;

	fputs("static ", o);
	emit_type(e, fn->ty);
	fprintf(o, " gxf_%s(void *gxt_c", fn_cname(e, fn));
	for (p = fn->fn.params; p; p = p->next) {
		fputs(", ", o);
		emit_type(e, p->ty);
		fprintf(o, " v_%s", p->param.name);
	}
	fprintf(o, ") { (void)gxt_c; %s%s(", fn->ty == &ty_void ? "" : "return ", fn_cname(e, fn));
	for (p = fn->fn.params; p; p = p->next)
		fprintf(o, "%sv_%s", p == fn->fn.params ? "" : ", ", p->param.name);
	fputs("); }\n", o);
}

/* xs.sort(less): a stable bottom-up merge sort; the scratch buffer is malloc'd
 * and freed (not the arena: sorting must not grow it). */
static void emit_sort(struct emitter *e, const struct type *t)
{
	FILE *o = e->o;
	const char *S = sort_sfx(e, t), *T = ctype(e, t->elem);
	struct type *ps[2], *lt;

	ps[0] = ps[1] = t->elem;
	lt = type_fn(e->a, ps, 2, &ty_bool);
	if (t->sort & 2) { /* the natural order */
		if (t->elem == &ty_string)
			fprintf(o, "static bool gxr_lt_%s(void *c, gxr_str a, gxr_str b) { (void)c; return gxr_str_cmp(a, b) < 0; }\n", S);
		else if (t->elem == &ty_decimal)
			fprintf(o, "static bool gxr_lt_%s(void *c, gxr_dec a, gxr_dec b) { (void)c; return gxr_dec_cmp(a, b) < 0; }\n", S);
		else
			fprintf(o, "static bool gxr_lt_%s(void *c, %s a, %s b) { (void)c; return a < b; }\n", S, T, T);
	}
	fprintf(o, "static inline void gxr_sort_%s(%s s, %s less, int line)\n{\n"
	           "\t%s *a = s.ptr;\n" /* one declarator each: T may be a pointer type */
	           "\t%s *b;\n"
	           "\t%s *tmp;\n"
	           "\tsize_t n = s.len, w, i;\n"
	           "\tif (n < 2)\n\t\treturn;\n"
	           "\tif (n > SIZE_MAX / 2 / sizeof *a)\n\t\tgxr_panic(line, \"slice too large to sort\");\n"
	           "\tb = tmp = malloc(n * sizeof *a);\n"
	           "\tif (!tmp)\n\t\tgxr_panic(line, \"out of memory\");\n"
	           "\tfor (w = 1; w < n; w *= 2) {\n"
	           "\t\t%s *c;\n"
	           "\t\tfor (i = 0; i < n; i += 2 * w) {\n"
	           "\t\t\tsize_t mid = i + w < n ? i + w : n, hi = i + 2 * w < n ? i + 2 * w : n;\n"
	           "\t\t\tsize_t l = i, r = mid, k = i;\n"
	           "\t\t\twhile (l < mid && r < hi)\n"
	           "\t\t\t\tb[k++] = less.code(less.ctx, a[r], a[l]) ? a[r++] : a[l++]; /* ties keep the left: stable */\n"
	           "\t\t\twhile (l < mid)\n\t\t\t\tb[k++] = a[l++];\n"
	           "\t\t\twhile (r < hi)\n\t\t\t\tb[k++] = a[r++];\n"
	           "\t\t}\n"
	           "\t\tc = a;\n\t\ta = b;\n\t\tb = c;\n"
	           "\t}\n"
	           "\tif (a != s.ptr)\n\t\tmemcpy(s.ptr, a, n * sizeof *a);\n"
	           "\tfree(tmp);\n}\n", S, t->cname, lt->cname, T, T, T, T);
}

/* Built-in library. It uses the []string, !string, !i64 and ?usize typedefs,
 * so it is emitted after them; the checker always interns those types. */
static const char *const runtime_lib[] = {
	"\n/* ---- G library ---- */\n"
	"/* an Error; with kind System, code is an errno and picks the kind (System\n"
	" * if none fits); the code is kept either way */\n"
	"static inline gxs_Error gxr_err(uint32_t kind, int64_t code, gxr_str msg)\n"
	"{\n"
	"\tif (kind == gxk_9ErrorKind_System) {\n"
	"\t\tint e = (int)code;\n"
	"\t\tif (e == ENOENT) kind = gxk_9ErrorKind_NotFound;\n"
	"\t\telse if (e == EEXIST) kind = gxk_9ErrorKind_Exists;\n"
	"\t\telse if (e == EACCES || e == EPERM) kind = gxk_9ErrorKind_Denied;\n"
	"#ifdef ENOTDIR\n"
	"\t\telse if (e == ENOTDIR) kind = gxk_9ErrorKind_NotDir;\n"
	"#endif\n"
	"#ifdef EISDIR\n"
	"\t\telse if (e == EISDIR) kind = gxk_9ErrorKind_IsDir;\n"
	"#endif\n"
	"#ifdef ENOTEMPTY\n"
	"\t\telse if (e == ENOTEMPTY) kind = gxk_9ErrorKind_NotEmpty;\n"
	"#endif\n"
	"\t\telse if (e == EINVAL) kind = gxk_9ErrorKind_Invalid;\n"
	"\t\telse if (e == EINTR) kind = gxk_9ErrorKind_Interrupted;\n"
	"\t\telse if (e == EAGAIN || e == EWOULDBLOCK) kind = gxk_9ErrorKind_WouldBlock;\n"
	"#ifdef ECANCELED\n"
	"\t\telse if (e == ECANCELED) kind = gxk_9ErrorKind_Cancelled; /* a task's wait, cancelled */\n"
	"#endif\n"
	"#ifdef ECONNRESET\n"
	"\t\telse if (e == EPIPE || e == ECONNRESET) kind = gxk_9ErrorKind_Broken;\n"
	"#endif\n"
	"\t\telse if (e == EFBIG || e == E2BIG || e == ENAMETOOLONG || e == ERANGE) kind = gxk_9ErrorKind_TooLarge;\n"
	"\t}\n"
	"\treturn (gxs_Error){ .f_kind = { kind }, .f_code = code, .f_msg = msg };\n"
	"}\n"
	"static inline gxr_str gxr_cs(const char *p)\n"
	"{\n"
	"\treturn (gxr_str){ p, strlen(p) };\n"
	"}\n"
	"static inline int gxr_space(char c)\n"
	"{\n"
	"\treturn c == ' ' || c == '\\t' || c == '\\n' || c == '\\r';\n"
	"}\n"
	"static inline void gxr_eprintln(gxr_str s)\n"
	"{\n"
	"\tfflush(stdout);\n"
	"\t(void)gxr_putline(stderr, s);\n"
	"}\n"
	"static inline void gxr_eprint(gxr_str s)\n"
	"{\n"
	"\tfflush(stdout);\n"
	"\tif (s.len)\n"
	"\t\t(void)fwrite(s.ptr, 1, s.len, stderr);\n"
	"\tfflush(stderr);\n"
	"}\n"
	"/* a failed write to stdout, said as GNU does: PROG: write error: REASON */\n"
	"static void gxr_werr_report(int *rc)\n"
	"{\n"
	"\tconst char *name = gxr_argv && gxr_argv[0] ? gxr_argv[0] : \"gx\", *sl = strrchr(name, '/');\n"
	"\tif (fflush(stdout) == EOF)\n"
	"\t\tgxr_wfail();\n"
	"\tif (!gxr_werrno)\n"
	"\t\treturn;\n"
	"\tfprintf(stderr, \"%s: write error: %s\\n\", sl ? sl + 1 : name, strerror(gxr_werrno));\n"
	"\tif (*rc == 0)\n"
	"\t\t*rc = 1;\n"
	"}\n"
	"static inline _Noreturn void gxr_exit(int64_t code)\n"
	"{\n"
	"\tint rc = (int)code;\n"
	"\tgxr_werr_report(&rc);\n"
	"\tgxr_stats();\n"
	"\texit(rc);\n"
	"}\n"
	,
	"static inline gxr_str gxr_str_trim(gxr_str s, int line)\n"
	"{\n"
	"\tsize_t a = 0, b = s.len;\n"
	"\t(void)line;\n"
	"\twhile (a < b && gxr_space(s.ptr[a]))\n"
	"\t\ta++;\n"
	"\twhile (b > a && gxr_space(s.ptr[b - 1]))\n"
	"\t\tb--;\n"
	"\treturn (gxr_str){ s.ptr + a, b - a };\n"
	"}\n"
	"static inline bool gxr_str_starts_with(gxr_str s, gxr_str p, int line)\n"
	"{\n"
	"\t(void)line;\n"
	"\treturn p.len <= s.len && memcmp(s.ptr, p.ptr, p.len) == 0;\n"
	"}\n"
	"static inline bool gxr_str_ends_with(gxr_str s, gxr_str p, int line)\n"
	"{\n"
	"\t(void)line;\n"
	"\treturn p.len <= s.len && memcmp(s.ptr + s.len - p.len, p.ptr, p.len) == 0;\n"
	"}\n"
	"static inline bool gxr_str_find(gxr_str s, gxr_str sub, size_t *at)\n"
	"{\n"
	"\tsize_t i;\n"
	"\tif (sub.len == 1 && s.len) { /* one byte: memchr, many times the loop's speed */\n"
	"\t\tconst char *p = memchr(s.ptr, (unsigned char)sub.ptr[0], s.len);\n"
	"\t\tif (p)\n"
	"\t\t\t*at = (size_t)(p - (const char *)s.ptr);\n"
	"\t\treturn p != 0;\n"
	"\t}\n"
	"\tfor (i = 0; i + sub.len <= s.len; i++)\n"
	"\t\tif (memcmp(s.ptr + i, sub.ptr, sub.len) == 0) {\n"
	"\t\t\t*at = i;\n"
	"\t\t\treturn true;\n"
	"\t\t}\n"
	"\treturn false;\n"
	"}\n"
	"static inline bool gxr_str_contains(gxr_str s, gxr_str sub, int line)\n"
	"{\n"
	"\tsize_t at;\n"
	"\t(void)line;\n"
	"\treturn gxr_str_find(s, sub, &at);\n"
	"}\n"
	"static inline gxr_opt_i64 gxr_str_index(gxr_str s, gxr_str sub, int line)\n"
	"{\n"
	"\tsize_t at;\n"
	"\t(void)line;\n"
	"\tif (gxr_str_find(s, sub, &at))\n"
	"\t\treturn (gxr_opt_i64){ .ok = true, .val = (int64_t)at };\n"
	"\treturn (gxr_opt_i64){ .ok = false };\n"
	"}\n"
	,
	"static inline gxr_opt_i64 gxr_str_last_index(gxr_str s, gxr_str sub, int line)\n"
	"{\n"
	"\tsize_t i = s.len >= sub.len ? s.len - sub.len + 1 : 0;\n"
	"\t(void)line;\n"
	"\twhile (i-- > 0)\n"
	"\t\tif (memcmp(s.ptr + i, sub.ptr, sub.len) == 0)\n"
	"\t\t\treturn (gxr_opt_i64){ .ok = true, .val = (int64_t)i };\n"
	"\treturn (gxr_opt_i64){ .ok = false };\n"
	"}\n"
	"/* every old (left to right, not overlapping) replaced by new: a new string */\n"
	"static inline gxr_str gxr_str_replace(gxr_str s, gxr_str old, gxr_str new_, int line)\n"
	"{\n"
	"\tsize_t i = 0, n = 0, o = 0;\n"
	"\tchar *p;\n"
	"\tif (old.len == 0)\n"
	"\t\tgxr_panic(line, \"replace of an empty string\");\n"
	"\twhile (i + old.len <= s.len)\n"
	"\t\tif (memcmp(s.ptr + i, old.ptr, old.len) == 0)\n"
	"\t\t\tn++, i += old.len;\n"
	"\t\telse\n"
	"\t\t\ti++;\n"
	"\tif (n && new_.len > old.len && n > (SIZE_MAX / 2 - s.len) / (new_.len - old.len))\n"
	"\t\tgxr_panic(line, \"string too large\");\n"
	"\tp = gxr_alloc(s.len + n * new_.len - n * old.len + 1, line);\n"
	"\tfor (i = 0; i < s.len;)\n"
	"\t\tif (i + old.len <= s.len && memcmp(s.ptr + i, old.ptr, old.len) == 0) {\n"
	"\t\t\tif (new_.len)\n"
	"\t\t\t\tmemcpy(p + o, new_.ptr, new_.len);\n"
	"\t\t\to += new_.len;\n"
	"\t\t\ti += old.len;\n"
	"\t\t} else {\n"
	"\t\t\tp[o++] = s.ptr[i++];\n"
	"\t\t}\n"
	"\tp[o] = '\\0';\n"
	"\treturn (gxr_str){ p, o };\n"
	"}\n"
	"static inline gxr_slice_str gxr_str_split(gxr_str s, gxr_str sep, int line)\n"
	"{\n"
	"\tgxr_slice_str out = { NULL, 0, 0, NULL };\n"
	"\tsize_t i = 0, start = 0;\n"
	"\tif (sep.len == 0)\n"
	"\t\tgxr_panic(line, \"split with an empty separator\");\n"
	"\twhile (i + sep.len <= s.len) {\n"
	"\t\tif (memcmp(s.ptr + i, sep.ptr, sep.len) == 0) {\n"
	"\t\t\tgxr_push_str(&out, (gxr_str){ s.ptr + start, i - start }, line);\n"
	"\t\t\ti += sep.len;\n"
	"\t\t\tstart = i;\n"
	"\t\t} else {\n"
	"\t\t\ti++;\n"
	"\t\t}\n"
	"\t}\n"
	"\tgxr_push_str(&out, (gxr_str){ s.ptr + start, s.len - start }, line);\n"
	"\treturn out;\n"
	"}\n"
	"static inline gxr_slice_str gxr_str_fields(gxr_str s, int line)\n"
	"{\n"
	"\tgxr_slice_str out = { NULL, 0, 0, NULL };\n"
	"\tsize_t i = 0, start;\n"
	"\tfor (;;) {\n"
	"\t\twhile (i < s.len && gxr_space(s.ptr[i]))\n"
	"\t\t\ti++;\n"
	"\t\tif (i == s.len)\n"
	"\t\t\tbreak;\n"
	"\t\tstart = i;\n"
	"\t\twhile (i < s.len && !gxr_space(s.ptr[i]))\n"
	"\t\t\ti++;\n"
	"\t\tgxr_push_str(&out, (gxr_str){ s.ptr + start, i - start }, line);\n"
	"\t}\n"
	"\treturn out;\n"
	"}\n"
	,
	"static inline gxr_res_i64 gxr_num_err(const char *what, gxr_str s, int line)\n"
	"{\n"
	"\treturn (gxr_res_i64){ .ok = false, .err = gxr_err(what[0] == 'n' ? gxk_9ErrorKind_TooLarge : gxk_9ErrorKind_Invalid, 0,\n"
	"\t\tgxr_str_join(3, (gxr_str[3]){ gxr_cs(what), s, gxr_cs(\"'\") }, line)) };\n"
	"}\n"
	"static inline gxr_res_i64 gxr_str_parse_int(gxr_str s, int line)\n"
	"{\n"
	"\tsize_t i = 0;\n"
	"\tbool neg = false;\n"
	"\tuint64_t v = 0, lim;\n"
	"\tif (i < s.len && (s.ptr[i] == '+' || s.ptr[i] == '-')) {\n"
	"\t\tneg = s.ptr[i] == '-';\n"
	"\t\ti++;\n"
	"\t}\n"
	"\tif (i == s.len)\n"
	"\t\treturn gxr_num_err(\"invalid number '\", s, line);\n"
	"\tlim = neg ? (uint64_t)INT64_MAX + 1 : (uint64_t)INT64_MAX;\n"
	"\tfor (; i < s.len; i++) {\n"
	"\t\tunsigned d;\n"
	"\t\tif (s.ptr[i] < '0' || s.ptr[i] > '9')\n"
	"\t\t\treturn gxr_num_err(\"invalid number '\", s, line);\n"
	"\t\td = (unsigned)(s.ptr[i] - '0');\n"
	"\t\tif (v > (lim - d) / 10)\n"
	"\t\t\treturn gxr_num_err(\"number out of range '\", s, line);\n"
	"\t\tv = v * 10 + d;\n"
	"\t}\n"
	"\tif (neg)\n"
	"\t\treturn (gxr_res_i64){ .ok = true, .val = v == (uint64_t)INT64_MAX + 1 ? INT64_MIN : -(int64_t)v };\n"
	"\treturn (gxr_res_i64){ .ok = true, .val = (int64_t)v };\n"
	"}\n"
	,
	"static inline gxr_res_f64 gxr_str_parse_float(gxr_str s, int line)\n"
	"{\n"
	"\tconst char *p = gxr_str_cstr(s, line);\n"
	"\tchar *end;\n"
	"\tdouble v;\n"
	"\tif (s.len && !gxr_space(s.ptr[0])) {\n"
	"\t\terrno = 0;\n"
	"\t\tv = strtod(p, &end);\n"
	"\t\tif (end == p + s.len) {\n"
	"\t\t\tif (errno == ERANGE && (v > 1.0 || v < -1.0))\n"
	"\t\t\t\treturn (gxr_res_f64){ .ok = false, .err = gxr_err(gxk_9ErrorKind_TooLarge, 0, gxr_str_join(3,\n"
	"\t\t\t\t\t(gxr_str[3]){ gxr_cs(\"number out of range '\"), s, gxr_cs(\"'\") }, line)) };\n"
	"\t\t\treturn (gxr_res_f64){ .ok = true, .val = v };\n"
	"\t\t}\n"
	"\t}\n"
	"\treturn (gxr_res_f64){ .ok = false, .err = gxr_err(gxk_9ErrorKind_Invalid, 0, gxr_str_join(3,\n"
	"\t\t(gxr_str[3]){ gxr_cs(\"invalid number '\"), s, gxr_cs(\"'\") }, line)) };\n"
	"}\n"
	"static inline gxr_str gxr_str_from_bytes(gxr_slice_u8 b, int line)\n"
	"{\n"
	"\tchar *p;\n"
	"\tif (b.len > PTRDIFF_MAX - 1) /* no object is larger */\n"
	"\t\tgxr_panic(line, \"string too long\");\n"
	"\tp = gxr_alloc(b.len + 1, line);\n"
	"\tif (b.len)\n"
	"\t\tmemcpy(p, b.ptr, b.len);\n"
	"\tp[b.len] = '\\0';\n"
	"\treturn (gxr_str){ p, b.len };\n"
	"}\n"
	"static inline gxr_str gxr_str_from_byte(uint8_t c, int line)\n"
	"{\n"
	"\tchar *p = gxr_alloc(2, line);\n"
	"\tp[0] = (char)c;\n"
	"\tp[1] = '\\0';\n"
	"\treturn (gxr_str){ p, 1 };\n"
	"}\n"
	"static inline char *gxr_cptr(gxr_slice_u8 b, int line)\n"
	"{\n"
	"\tif (!b.len)\n"
	"\t\tgxr_panic(line, \"cptr() of an empty slice\");\n"
	"\treturn (char *)b.ptr;\n"
	"}\n"
	"static inline gxr_str gxr_join(gxr_slice_str xs, gxr_str sep, int line)\n"
	"{\n"
	"\tsize_t total = 0, off = 0, i;\n"
	"\tchar *p;\n"
	"\tfor (i = 0; i < xs.len; i++) {\n"
	"\t\tsize_t add = xs.ptr[i].len + (i ? sep.len : 0);\n"
	"\t\tif (add > SIZE_MAX - 1 - total)\n"
	"\t\t\tgxr_panic(line, \"string too long\");\n"
	"\t\ttotal += add;\n"
	"\t}\n"
	"\tp = gxr_alloc(total + 1, line);\n"
	"\tfor (i = 0; i < xs.len; i++) {\n"
	"\t\tif (i) {\n"
	"\t\t\tmemcpy(p + off, sep.ptr, sep.len);\n"
	"\t\t\toff += sep.len;\n"
	"\t\t}\n"
	"\t\tmemcpy(p + off, xs.ptr[i].ptr, xs.ptr[i].len);\n"
	"\t\toff += xs.ptr[i].len;\n"
	"\t}\n"
	"\tp[total] = '\\0';\n"
	"\treturn (gxr_str){ p, total };\n"
	"}\n"
	,
	NULL
};

static void emit_all(struct arena *a, FILE *o, const char *path, struct node *root, int iso)
{
	struct emitter e;
	struct node *n, *mainfn = NULL;

	memset(&e, 0, sizeof e);
	e.ctx = P_POSTFIX;
	e.o = o;
	e.path = path;
	e.a = a;
	e.depth = 0;
	e.tmp = 0;
	e.ret = &ty_void;
	e.frames = NULL;
	fputs("/* generated by gxc; do not edit */\n", o);
	if (src_msun) /* its terms: the notice is preserved (THIRD-PARTY) */
		fputs("/* Parts of this file are translated from Sun's fdlibm, by way of FreeBSD msun:\n"
		      " * Copyright (C) 1993 by Sun Microsystems, Inc. All rights reserved.\n"
		      " * Developed at SunSoft, a Sun Microsystems, Inc. business. Permission to\n"
		      " * use, copy, modify, and distribute this software is freely granted,\n"
		      " * provided that this notice is preserved. */\n", o);
	if (src_whatwg) /* BSD 3-Clause: the notice is preserved (THIRD-PARTY) */
		fputs("/* The table of HTML5 named character references is the WHATWG HTML Standard's:\n"
		      " * Copyright © WHATWG (Apple, Google, Mozilla, Microsoft).\n"
		      " *\n"
		      " * Redistribution and use in source and binary forms, with or without\n"
		      " * modification, are permitted provided that the following conditions are met:\n"
		      " *\n"
		      " * 1. Redistributions of source code must retain the above copyright notice, this\n"
		      " *    list of conditions and the following disclaimer.\n"
		      " *\n"
		      " * 2. Redistributions in binary form must reproduce the above copyright notice,\n"
		      " *    this list of conditions and the following disclaimer in the documentation\n"
		      " *    and/or other materials provided with the distribution.\n"
		      " *\n"
		      " * 3. Neither the name of the copyright holder nor the names of its\n"
		      " *    contributors may be used to endorse or promote products derived from\n"
		      " *    this software without specific prior written permission.\n"
		      " *\n"
		      " * THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS \"AS IS\"\n"
		      " * AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE\n"
		      " * IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE\n"
		      " * DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE LIABLE\n"
		      " * FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL\n"
		      " * DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR\n"
		      " * SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER\n"
		      " * CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY,\n"
		      " * OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE\n"
		      " * OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE. */\n", o);
	/* gcc and clang flag runtime helpers and imported functions a program
	 * doesn't use, and clang the parentheses of fully parenthesized
	 * conditions and a variable assigned to itself; neither is a problem in generated code */
	fputs("#ifdef __GNUC__\n"
	      "#pragma GCC diagnostic ignored \"-Wunused-function\"\n"
	      "#endif\n"
	      "#if defined(__GNUC__) && !defined(__clang__) && __GNUC__ >= 12\n"
	      "/* a borrow record lives on the stack and is linked into a thread's list until\n"
	      " * its scope's cleanup unlinks it: gcc -O3 sees the store and not the unlink */\n"
	      "#pragma GCC diagnostic ignored \"-Wdangling-pointer\"\n"
	      "#endif\n"
	      "#ifdef __clang__\n"
	      "#pragma clang diagnostic ignored \"-Wparentheses-equality\"\n"
	      "/* x = x is legal G (it makes a mut needed); clang -Wself-assign is an error under -Werror */\n"
	      "#pragma clang diagnostic ignored \"-Wself-assign\"\n"
	      "#endif\n", o);
	/* each float operation rounds on its own: clang would fuse a * b + c into
	 * one FMA where the target has it (-march=native), and print otherwise;
	 * gcc doesn't under -std=c11 (and warns at the pragma) */
	fputs("#ifdef __clang__\n"
	      "#pragma STDC FP_CONTRACT OFF\n"
	      "#endif\n", o);
	for (n = root->root.items; n; n = n->next)
		if (n->kind == N_LINK)
			fprintf(o, "/* link: -l%s */\n", n->raw.text);
	if (iso && check_uses_tasks())
		die("%s: tasks (taskgroup, spawn, yield, sleep) need POSIX: not with -s (strict ISO C)", path);
	if (iso && check_uses_threads())
		die("%s: parallel needs POSIX threads: not with -s (strict ISO C)", path);
	{ /* #signals cancel (the default), for programs with taskgroups */
		int on = check_uses_tasks() && !iso;

		for (n = root->root.items; n; n = n->next)
			if (n->kind == N_SETTING && !(n->line >> LINE_SHIFT) && strcmp(n->raw.name, "signals") == 0 &&
			    strcmp(n->raw.text, "default") == 0)
				on = 0;
		if (on)
			fputs("#define GXR_SIGNALS 1\n", o);
	}
	for (n = root->root.items; n; n = n->next) /* #taskstack, #maphash: the main file's */
		if (n->kind == N_SETTING && !(n->line >> LINE_SHIFT)) {
			if (strcmp(n->raw.name, "taskstack") == 0)
				fprintf(o, "#define GXR_STACK_SIZE ((size_t)%s)\n", n->raw.text);
			else if (strcmp(n->raw.name, "maphash") == 0 && strcmp(n->raw.text, "fast") == 0)
				fputs("#define GXR_MAPHASH_FAST 1\n", o);
			else if (strcmp(n->raw.name, "maphash") == 0 && strcmp(n->raw.text, "sip") == 0)
				fputs("#define GXR_MAPHASH_SIP 1\n", o);
		}
	if (check_uses_tasks())
		fputs("#define GXR_TASKS 1\n", o);
	if (check_uses_blocking())
		fputs("#define GXR_BLOCKING 1\n", o);
	if (check_uses_threads()) /* the runtime's state per thread: _Thread_local */
		fputs("#define GXR_THREADS 1\n#ifdef __TINYC__\n"
		      "#error \"this program runs threads (parallel): tcc has no thread-local storage; use gcc or clang\"\n"
		      "#endif\n", o);
	if (!iso) /* _DEFAULT_SOURCE: task stacks' MAP_ANONYMOUS, sigaltstack */
		fputs("#define GXR_POSIX 1\n"
		      "#ifndef _POSIX_C_SOURCE\n#define _POSIX_C_SOURCE 200809L\n#endif\n"
		      "#ifndef _DEFAULT_SOURCE\n#define _DEFAULT_SOURCE 1\n#endif\n"
		      "#ifndef _DARWIN_C_SOURCE\n#define _DARWIN_C_SOURCE 1\n#endif\n", o);
	fputs(std_includes, o);
	if (!iso)
		fputs("#include <signal.h>\n#include <sys/resource.h>\n#include <unistd.h>\n", o);
	if (check_uses_threads())
		fputs("#include <pthread.h>\n", o);
	else if (check_uses_blocking()) /* tcc runs such calls in place */
		fputs("#ifndef __TINYC__\n#include <pthread.h>\n#endif\n", o);
	if (check_uses_tasks())
		fputs("#include <fcntl.h>\n#include <sys/mman.h>\n#include <sys/socket.h>\n#include <time.h>\n#include <unistd.h>\n"
		      "#if defined(__linux__) && !defined(__TINYC__) /* tcc ignores epoll_event's packed layout */\n"
		      "#define GXR_EPOLL 1\n#include <sys/epoll.h>\n#else\n#define GXR_EPOLL 0\n#include <poll.h>\n#endif\n"
		      "#if !((defined(__x86_64__) || defined(__aarch64__)) && !defined(GXR_UCONTEXT))\n"
		      "#include <ucontext.h>\n#endif\n", o);
	for (n = root->root.items; n; n = n->next)
		if (n->kind == N_INCLUDE)
			fprintf(o, "%s\n", n->raw.text);
	emit_runtime(&e);
	for (n = root->root.items; n; n = n->next)
		if (n->kind == N_CFN && n->fn.body) { /* C functions written in G: C blocks may call them */
			emit_cfn_sig(&e, n);
			fputs(";\n", o);
		}
	{
		int blocks = 0;

		for (n = root->root.items; n; n = n->next)
			if (n->kind == N_CBLOCK) {
				line_dir(&e, n->line);
				fprintf(o, "%s\n", n->raw.text);
				blocks = 1;
			}
		for (n = root->root.items; n; n = n->next) /* after the blocks: they may define the structs */
			if (n->kind == N_STRUCT && n->struct_.c && !n->aux && n->ty && n->struct_.fields)
				blocks |= emit_cstruct_checks(&e, n);
		/* what follows is the C gxc writes, not the block's file: gxc's main
		 * replaces this with a #line naming the output and its real line, or
		 * else the runtime after it would count on in the last block's file
		 * (check-analyze's findings moved with every change to the runtime) */
		if (blocks)
			fputs("#line GXC_OUTPUT\n", o);
	}
	emit_structs(&e);
	{
		const char *const *p;

		for (p = runtime_lib; *p; p++)
			fputs(*p, o);
		if (check_uses_flush())
			fputs("static gxr_res_void gxr_flush_r(void)\n{\n"
			      "\tint e = gxr_flush_take();\n"
			      "\tif (!e)\n\t\treturn (gxr_res_void){ .ok = true };\n"
			      "\treturn (gxr_res_void){ .ok = false, .err = gxr_err(gxk_9ErrorKind_System, e,\n"
			      "\t\tgxr_str_join(2, (gxr_str[2]){ gxr_cs(\"write error: \"), gxr_cs(strerror(e)) }, 0)) };\n}\n", o);
		if (check_uses_tasks()) /* a task's failure: the first one fails (and cancels) its group */
			fputs("static void gxr_task_failed(gxs_Error e)\n{\n"
			      "\tstruct gxr_group *g = gxr_self->group;\n"
			      "\tstruct gxr_arena *const sv = gxr_cur;\n"
			      "\tif (g->failed || !g->err)\n\t\treturn; /* errors after the first are dropped */\n"
			      "\tgxr_cur = g->arena; /* the message outlives the task: where the group opened */\n"
			      "\te.f_msg = gxr_copy_str(e.f_msg, 0);\n"
			      "\tgxr_cur = sv;\n"
			      "\t*(gxs_Error *)g->err = e;\n"
			      "\tg->failed = 1;\n"
			      "\tgxr_group_cancel(g);\n}\n"
			      /* a group's timeout: its error, unless a task failed first */
			      "static void gxr_group_timedout(struct gxr_group *g)\n{\n"
			      "\tif (g->failed || !g->err)\n\t\treturn;\n"
			      "\t*(gxs_Error *)g->err = gxr_err(gxk_9ErrorKind_TimedOut, 0, (gxr_str){ \"timed out\", 9 });\n"
			      "\tg->failed = 1;\n}\n", o);
		if (check_uses_tasks()) /* waits that fail when the task is cancelled (gxr_waited) */
			fputs("static gxs_Error gxr_cancel_error(void)\n{\n"
			      "\treturn gxr_err(gxk_9ErrorKind_Cancelled, 0, (gxr_str){ \"cancelled\", 9 });\n}\n"
			      "static gxs_Error gxr_timeout_error(void)\n{\n"
			      "\treturn gxr_err(gxk_9ErrorKind_TimedOut, 0, (gxr_str){ \"timed out\", 9 });\n}\n"
			      /* r: 0, 1 (cancelled) or 2 (timed out) */
			      "static inline gxr_res_void gxr_waited(int r)\n{\n"
			      "\treturn !r ? (gxr_res_void){ .ok = true }\n"
			      "\t          : (gxr_res_void){ .ok = false, .err = r == 1 ? gxr_cancel_error() : gxr_timeout_error() };\n}\n", o);
		emit_parallels(&e);
		if (check_uses_decimal())
			fputs("static inline gxr_res_dec gxr_str_parse_decimal(gxr_str s, int line)\n{\n"
			      "\tgxr_dec d;\n"
			      "\tif (!gxr_dec_parse(s.ptr, s.len, &d, line))\n"
			      "\t\treturn (gxr_res_dec){ .ok = false,\n"
			      "\t\t\t.err = gxr_err(gxk_9ErrorKind_Invalid, 0, gxr_str_cat((gxr_str){ \"not a decimal number: \", 22 }, s, line)) };\n"
			      "\treturn (gxr_res_dec){ .ok = true, .val = d };\n}\n", o);
	}

	for (n = root->root.items; n; n = n->next)
		if (n->kind == N_CONST && n->sym && n->sym->kind == SYM_TABLE && n->sym->type)
			emit_table(&e, n);
	emit_rodata(&e, root);
	fputs("\n/* ---- prototypes ---- */\n", o);
	for (n = root->root.items; n; n = n->next) /* blocks: a pool thread makes the call */
		if (n->kind == N_CFN && n->fn.blocking && !n->fn.body)
			emit_blocking_wrapper(&e, n);
	for (n = root->root.items; n; n = n->next)
		if ((n->kind == N_FN && !n->fn.generic) || (n->kind == N_CFN && n->fn.body)) {
			emit_sig(&e, n);
			fputs(";\n", o);
			if (strcmp(n->fn.name, "main") == 0 && !n->fn.recv && !(n->line >> LINE_SHIFT))
				mainfn = n;
		}
	for (n = root->root.items; n; n = n->next) {
		if (n->kind == N_FN && !n->fn.generic && n->fn.valued)
			emit_thunk(&e, n);
		if (n->kind == N_FN && !n->fn.generic && n->fn.bound)
			emit_bound_thunk(&e, n);
	}
	emit_iface_tables(&e);
	for (n = root->root.items; n; n = n->next)
		if (n->kind == N_FN && !n->fn.generic && n->fn.spawned)
			emit_task_entry(&e, n);
	for (n = root->root.items; n; n = n->next)
		if ((n->kind == N_FN && !n->fn.generic) || (n->kind == N_CFN && n->fn.body)) {
			fputc('\n', o);
			emit_fn(&e, n);
			if (n->kind == N_CFN) {
				fputc('\n', o);
				emit_cfn(&e, n);
			}
		}
	if (mainfn || emit_tests) {
		const char *mode = "line";

		for (n = root->root.items; n; n = n->next)
			if (n->kind == N_SETTING && !(n->line >> LINE_SHIFT) && strcmp(n->raw.name, "stdout") == 0)
				mode = n->raw.text;
		fputs("\nint main(int argc, char **argv)\n{\n\tint rc = 0;\n", o);
		if (!iso)
			fputs("#if GXR_FAULT\n\tgxr_fault_main(&rc);\n#endif\n", o);
		/* #stdout (default line): before any output */
		if (strcmp(mode, "none") == 0)
			fputs("\tsetvbuf(stdout, NULL, _IONBF, 0);\n", o);
		else
			fprintf(o, "\tsetvbuf(stdout, NULL, %s, BUFSIZ);\n", mode[0] == 'f' ? "_IOFBF" : "_IOLBF");
		fputs("\tgxr_argc = argc;\n\tgxr_argv = argv;\n", o);
		if (check_uses_tasks() && !iso) /* SIGINT, SIGTERM cancel the taskgroups (#signals) */
			fputs("#if GXR_SIGNALS\n\tgxr_signals_init();\n#endif\n", o);
		if (emit_tests)
			emit_test_main(&e, root);
		else
			fputs(mainfn->ty == &ty_void ? "\tgx_main();\n" : "\trc = (int)gx_main();\n", o);
		fputs("\tgxr_werr_report(&rc);\n"
		      "\tgxr_stats();\n"
		      "\tgxr_arena_free();\n"
		      "\treturn rc;\n"
		      "}\n", o);
	}
}

int emit_tests;
int emit_prov;

/* gxc -T: the body of main, listing the main file's tests or running one */
static void emit_test_main(struct emitter *e, struct node *root)
{
	FILE *o = e->o;
	const struct node *n;
	const char *s;

	fputs("\tif (argc < 2) {\n", o);
	for (n = root->root.items; n; n = n->next)
		if (n->kind == N_FN && n->fn.test && !(n->line >> LINE_SHIFT)) {
			fprintf(o, "\t\tputs(\"%d\\t", n->fn.test);
			for (s = n->fn.name; *s; s++)
				fprintf(o, *s == '"' || *s == '\\' ? "\\%c" : "%c", *s);
			fputs("\");\n", o);
		}
	fputs("\t\treturn 0;\n\t}\n\tswitch (atoi(argv[1])) {\n", o);
	for (n = root->root.items; n; n = n->next)
		if (n->kind == N_FN && n->fn.test && !(n->line >> LINE_SHIFT)) {
			fprintf(o, "\tcase %d: {\n\t\t%s const r = %s();\n", n->fn.test, ctype(e, n->ty), fn_cname(e, n));
			fprintf(o, "\t\tif (!r.ok) {\n"
			           "\t\t\tfprintf(stderr, \"%%s:%d: test failed: %%.*s\\n\", gxr_files[0], (int)r.err.f_msg.len, r.err.f_msg.ptr);\n"
			           "\t\t\trc = 1;\n\t\t}\n\t\tbreak;\n\t}\n", src_line(n->line));
		}
	fputs("\tdefault:\n\t\tfputs(\"no such test\\n\", stderr);\n\t\treturn 2;\n\t}\n", o);
}

/* struct C.x { f T ... }: what C can check of the declaration at compile
 * time, each check under the field's #line (so the compiler names the G
 * line): the field exists; a number has T's size, and for an integer of 4
 * bytes or more its signedness, and is integer or floating as T is; a C
 * struct or typedef held by value is that type. Pointer fields only exist
 * (a &C.char may stand for a char[N]); offsets aren't compared (a
 * declaration may name only some of the fields). 1 if it wrote any. */
static int emit_cstruct_checks(struct emitter *e, const struct node *n)
{
	FILE *o = e->o;
	const struct type *t = n->ty;
	const struct node *fd;
	const struct field *f;
	int wrote = 0;

	/* one line per field: #line names the next line only */
	for (fd = n->struct_.fields, f = t->fields; fd && f; fd = fd->next, f = f->next) {
		const struct type *ft = f->type;
		const char *gn = t->name, *fn = f->name, *c = t->cname;

		line_dir(e, fd->line);
		fprintf(o, "_Static_assert(sizeof(((%s *)0)->%s) > 0, \"gxc: %s has a field %s\");", c, fn, gn, fn);
		if (ft->kind == TY_INT || ft == &ty_bool) {
			int bytes = ft == &ty_bool ? (int)sizeof(_Bool) : ft->bits / 8;

			fprintf(o, " _Static_assert(sizeof(((%s *)0)->%s) == %d, \"gxc: %s.%s is %s in G (%d byte%s): the C field "
			        "is another size\");", c, fn, bytes, gn, fn, ft->name, bytes, bytes == 1 ? "" : "s");
			fprintf(o, " _Static_assert(!_Generic(((%s *)0)->%s, float: 1, double: 1, long double: 1, default: 0), "
			        "\"gxc: %s.%s is %s in G: the C field is floating point\");", c, fn, gn, fn, ft->name);
			if (ft->kind == TY_INT && ft->bits >= 32)
				fprintf(o, " _Static_assert(_Generic(((%s *)0)->%s, signed char: 1, short: 1, int: 1, long: 1, long long: 1, "
				        "default: 0) == %d, \"gxc: %s.%s is %s in G: the C field is %s\");", c, fn, ft->is_signed, gn, fn,
				        ft->name, ft->is_signed ? "unsigned" : "signed");
		} else if (ft->kind == TY_FLOAT) {
			const char *ct = ft->bits == 32 ? "float" : "double";

			fprintf(o, " _Static_assert(_Generic(((%s *)0)->%s, %s: 1, default: 0), \"gxc: %s.%s is %s in G: the C field "
			        "isn't a %s\");", c, fn, ct, gn, fn, ft->name, ct);
		} else if (ft->kind == TY_CNAME) {
			fprintf(o, " _Static_assert(_Generic(((%s *)0)->%s, %s: 1, default: 0), \"gxc: %s.%s is %s in G: the C field "
			        "is another type\");", c, fn, ft->cname, gn, fn, ft->name);
		}
		fputc('\n', o);
		wrote = 1;
	}
	return wrote;
}

/* the whole program into a temporary file, then through tidy_c */
void emit_file(struct arena *a, FILE *out, const char *path, struct node *root, int iso)
{
	FILE *t = tmpfile();
	char *text;
	long n;

	if (!t)
		die("emit: cannot create a temporary file");
	emit_all(a, t, path, root, iso);
	if (fflush(t) == EOF || (n = ftell(t)) < 0 || fseek(t, 0, SEEK_SET) != 0)
		die("emit: temporary file error");
	text = arena_alloc(a, (size_t)n + 1);
	if (fread(text, 1, (size_t)n, t) != (size_t)n)
		die("emit: temporary file error");
	fclose(t);
	tidy_c(text, (size_t)n, out);
}
