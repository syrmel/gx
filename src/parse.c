#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <string.h>
#include "parse.h"
#include "util.h"

struct parser {
	struct lexer lx;
	struct token tok; /* current token */
	struct arena *a;
	const char *path;
	int allow_value; /* a bare value may end the current statement (or blocks) */
	int no_composite; /* in an if/for header: Name{...} is not a literal */
	int fbits;        /* this file's index << LINE_SHIFT, or'ed into node lines */
	int depth;        /* brackets ( [ { consumed and not yet closed (for error recovery) */
	enum tok_kind open[256]; /* their kinds, innermost last (the first 256) */
	int prev_line;    /* the line of the token before tok */
	int tests;        /* test declarations so far */
	struct node *lits, **lits_tail; /* function literals of the declaration being parsed, lifted */
	const char *names[512]; /* names the functions being parsed declare (params, :=, for), in order */
	int nnames;
};

static void declared(struct parser *p, const char *name)
{
	if (p->nnames < 512)
		p->names[p->nnames++] = name;
}

/* Error recovery: an error longjmps to the innermost recovery point (a
 * statement in a block, or a top-level declaration), which skips to the
 * end of the broken construct and goes on. Up to MAX_PARSE_ERRORS. */
enum { MAX_PARSE_ERRORS = 20 };
static jmp_buf *recover;
static int nerrors;

int parse_errors(void)
{
	return nerrors;
}

/* How deep the tree being parsed is: nested expressions, blocks and types,
 * unary operators, else ifs, and the operators and postfixes of one chain
 * (a + b + c nests to the left). Every later pass recurses on the tree, and
 * the C compilers on what it becomes: past about 375 operators in a row
 * clang crashes, past 505 nested calls tcc runs out of its value stack. So
 * 256, as clang's own bracket depth; gxc itself then needs about 130 KB of
 * stack at most (500 bytes a level in its deepest pass; a nested
 * interpolation counts 5, see sub_expr). Restored by the recovery points.
 * No program in the repository nests past 64. */
enum { MAX_NEST = 256 };
static int nest;

static struct node *parse_expr(struct parser *p);
static struct node *parse_stmt(struct parser *p);
static void parse_fields(struct parser *p, struct node **tail);
static struct node *parse_or_block(struct parser *p);

/* ---- plumbing ---- */

static void advance(struct parser *p)
{
	if (p->tok.kind == T_LPAREN || p->tok.kind == T_LBRACK || p->tok.kind == T_LBRACE) {
		if (p->depth < 256)
			p->open[p->depth] = p->tok.kind;
		p->depth++;
	} else if ((p->tok.kind == T_RPAREN || p->tok.kind == T_RBRACK || p->tok.kind == T_RBRACE) && p->depth > 0) {
		p->depth--;
	}
	if (p->tok.len)
		p->prev_line = p->tok.line;
	p->tok = lex_next(&p->lx);
	if (p->tok.line > LINE_MASK)
		die("%s: too many lines (at most %d)", p->path, LINE_MASK);
}

static void describe(const struct token *t, char *buf, size_t n)
{
	int w = t->len > 40 ? 40 : (int)t->len;

	if (t->kind == T_SEMI && t->len == 0)
		snprintf(buf, n, "newline");
	else if (t->kind == T_END)
		snprintf(buf, n, "end of file");
	else if (t->kind == T_CBLOCK)
		snprintf(buf, n, "C block");
	else
		snprintf(buf, n, "'%.*s'", w, t->start);
}

static _Noreturn void fail(void)
{
	if (++nerrors >= MAX_PARSE_ERRORS) {
		fprintf(stderr, "too many syntax errors, stopping\n");
		exit(1);
	}
	if (!recover)
		exit(1);
	longjmp(*recover, 1);
}

static _Noreturn void error_at(struct parser *p, int line, int col, const char *code, const char *fmt, ...)
{
	char msg[512];
	va_list ap;

	va_start(ap, fmt);
	vsnprintf(msg, sizeof msg, fmt, ap);
	va_end(ap);
	fflush(stdout);
	fprintf(stderr, "%s:%d:%d: error: %s [%s]\n", p->path, line & LINE_MASK, col, msg, code);
	fail();
}

/* One level deeper (n levels: an interpolation's own parser counts more).
 * Too deep stops gxc: recovering would only find the same depth again. */
static void enter_n(struct parser *p, int n)
{
	nest += n;
	if (nest > MAX_NEST) {
		fflush(stdout);
		fprintf(stderr, "%s:%d:%d: error: nested too deeply (more than %d levels of expressions, blocks, "
		        "types, else ifs or operators in a row): split it up [" E0083 "]\n",
		        p->path, p->tok.line & LINE_MASK, p->tok.col, MAX_NEST);
		exit(1);
	}
}

static void enter(struct parser *p)
{
	enter_n(p, 1);
}

/* A keyword that reads like a name, so a program may well use it as one (not
 * else, return, if...: there the mistake is usually elsewhere). */
static int name_like(enum tok_kind k)
{
	switch (k) {
	case K_CHAN: case K_CONST: case K_ENUM: case K_IMPORT: case K_IN: case K_INTERFACE: case K_MAP: case K_MATCH: case K_OR:
	case K_POOL: case K_PUB: case K_SELECT: case K_SPAWN: case K_STRUCT: case K_GROUP: case K_TYPE:
		return 1;
	default:
		return 0;
	}
}

/* Habits from other languages (Go, C, Rust, V): where the parser stops on
 * what such a habit writes, one more sentence says what G writes. A row
 * matches where the error is (HW_ANY: anywhere), what was wanted (NULL:
 * anything), the token seen and, for an identifier, its text. The code
 * stays E0084; tests/check/habit_*_fail.gx hold one case each. */
enum habit_where { HW_ANY, HW_FOR, HW_LIT };

static const struct habit {
	enum habit_where where;
	const char *wanted;
	enum tok_kind kind;
	const char *text; /* an identifier's text, or NULL */
	const char *hint;
} habits[] = {
	{ HW_FOR, NULL, T_DECLARE, NULL, "G's for has no init; condition; step: write for i in 0..n { }, or for cond { }" },
	{ HW_FOR, NULL, T_ASSIGN, NULL, "G's for has no init; condition; step: write for i in 0..n { }, or for cond { }" },
	{ HW_FOR, NULL, T_SEMI, NULL, "G's for has no init; condition; step: write for i in 0..n { }, or for cond { }" },
	{ HW_ANY, NULL, T_IDENT, "as", "G converts with the type as a function: f64(x), not x as f64" },
	{ HW_ANY, "expression", T_ANDAND, NULL, "a line can't begin with && or ||: end the line before it with the operator" },
	{ HW_ANY, "expression", T_OROR, NULL, "a line can't begin with && or ||: end the line before it with the operator" },
	{ HW_LIT, "'}'", T_SEMI, NULL, "each field of a literal ends with a comma, the last one too when the '}' is on a line of its own" },
};

static const char *habit_hint(const struct parser *p, enum habit_where where, const char *wanted)
{
	size_t i;

	for (i = 0; i < sizeof habits / sizeof *habits; i++) {
		const struct habit *h = &habits[i];

		if ((h->where != HW_ANY && h->where != where) || (h->wanted && strcmp(h->wanted, wanted) != 0) ||
		    h->kind != p->tok.kind)
			continue;
		if (h->text && (p->tok.len != strlen(h->text) || strncmp(p->tok.start, h->text, p->tok.len) != 0))
			continue;
		if (p->tok.kind == T_ANDAND || p->tok.kind == T_OROR) { /* only a line's first token */
			if (p->tok.line <= p->prev_line)
				continue;
		}
		return h->hint;
	}
	return NULL;
}

/* the token after the current one, without taking it */
static struct token peek_tok(const struct parser *p)
{
	struct lexer save = p->lx;

	return lex_next(&save);
}

static _Noreturn void unexpected_in(struct parser *p, const char *wanted, enum habit_where where)
{
	char got[64];
	const char *hint = habit_hint(p, where, wanted);
	int rest = where == HW_FOR && hint; /* skip the rest of the header: recovery then skips the block */

	if (!hint && where == HW_ANY && strcmp(wanted, "'{'") == 0 && p->tok.kind == T_SEMI && p->tok.len == 0) {
		enum tok_kind nk = peek_tok(p).kind; /* if a\n && b { */

		if (nk == T_ANDAND || nk == T_OROR) {
			hint = "the next line begins with && or ||: end this line with the operator";
			rest = 1;
		}
	}

	describe(&p->tok, got, sizeof got);
	fflush(stdout);
	if (hint)
		fprintf(stderr, "%s:%d:%d: error: expected %s, got %s (%s) [" E0084 "]\n", p->path, p->tok.line, p->tok.col,
		        wanted, got, hint);
	else if (name_like(p->tok.kind) && (strcmp(wanted, "identifier") == 0 || strcmp(wanted, "expression") == 0))
		fprintf(stderr, "%s:%d:%d: error: expected %s, got %s (%s is a keyword) [" E0084 "]\n", p->path, p->tok.line,
		        p->tok.col, wanted, got, got); /* `in := 1`, `fn spawn()` */
	else
		fprintf(stderr, "%s:%d:%d: error: expected %s, got %s [" E0084 "]\n", p->path, p->tok.line, p->tok.col, wanted,
		        got);
	if (rest)
		while (p->tok.kind != T_LBRACE && p->tok.kind != T_END && (where == HW_ANY || !(p->tok.kind == T_SEMI && p->tok.len == 0)))
			advance(p);
	fail();
}

static _Noreturn void unexpected(struct parser *p, const char *wanted)
{
	unexpected_in(p, wanted, HW_ANY);
}

static int is_closer(enum tok_kind k)
{
	return k == T_RPAREN || k == T_RBRACK || k == T_RBRACE;
}

/* tok is a closer that doesn't match the innermost open bracket */
static int closes_other(const struct parser *p)
{
	enum tok_kind o = p->open[p->depth - 1], k = p->tok.kind;

	return is_closer(k) && !((k == T_RPAREN && o == T_LPAREN) || (k == T_RBRACK && o == T_LBRACK) ||
	                         (k == T_RBRACE && o == T_LBRACE));
}

/* After an error in a statement that began at bracket depth d, column col:
 * skip to its end: a ';' or newline at depth d (consumed), the '}' closing
 * the block it is in (left for the block), or (brackets left open) a line
 * starting at or left of col: G source is indented. */
static void skip_stmt(struct parser *p, int d, int col)
{
	while (p->tok.kind != T_END) {
		if (p->depth == d && p->tok.kind == T_SEMI) {
			advance(p);
			return;
		}
		if (p->depth <= d && p->tok.kind == T_RBRACE)
			return;
		if (p->depth < d)
			return;
		if (p->depth > d && p->depth <= 256 && closes_other(p)) {
			p->depth = d; /* closes something enclosing: give up on the unclosed brackets */
			continue;
		}
		if (p->tok.len && p->tok.line > p->prev_line && p->tok.col <= col && p->depth > d && !is_closer(p->tok.kind)) {
			p->depth = d; /* a line as far left as the statement: give up on the unclosed brackets */
			return;
		}
		advance(p);
	}
}

/* One statement of a block, or nothing if it had a syntax error (reported). */
static struct node *stmt_or_skip(struct parser *p)
{
	jmp_buf jb, *volatile saved = recover;
	volatile int d = p->depth, av = p->allow_value, nc = p->no_composite, col = p->tok.col, ns = nest;
	struct node *volatile s = NULL;

	recover = &jb;
	if (setjmp(jb) == 0) {
		s = parse_stmt(p);
		if (p->tok.kind != T_SEMI && p->tok.kind != T_RBRACE)
			unexpected(p, "newline or ';' after statement");
	} else {
		p->allow_value = av;
		p->no_composite = nc;
		nest = ns;
		skip_stmt(p, d, col);
		s = NULL;
	}
	recover = saved;
	return s;
}

static int accept(struct parser *p, enum tok_kind k)
{
	if (p->tok.kind != k)
		return 0;
	advance(p);
	return 1;
}

static struct token expect(struct parser *p, enum tok_kind k)
{
	struct token t = p->tok;
	char want[48];

	if (t.kind != k) {
		if (k >= T_LPAREN) /* punctuation and keywords get quoted */
			snprintf(want, sizeof want, "'%s'", tok_text(k));
		else
			snprintf(want, sizeof want, "%s", tok_text(k));
		unexpected(p, want);
	}
	advance(p);
	return t;
}

static struct node *mk(struct parser *p, enum node_kind k, const struct token *t)
{
	return node_new(p->a, k, t->line | p->fbits, t->col);
}

static struct node *mk_at(struct parser *p, enum node_kind k, const struct node *pos)
{
	return node_new(p->a, k, pos->line, pos->col);
}

static const char *text(struct parser *p, const struct token *t)
{
	return arena_strndup(p->a, t->start, t->len);
}

static int starts_type(enum tok_kind k);

static int is_c(const struct token *t)
{
	return t->kind == T_IDENT && t->len == 1 && t->start[0] == 'C';
}

/* `into` (and `keep`, keep_ahead), a mark only where a name couldn't stand (stage D: the
 * function stores data it makes through that parameter; it is also mut):
 * before a parameter's or receiver's name (named: into NAME TYPE, not the
 * parameter called into, into TYPE), before a function type's parameter
 * (into TYPE, not the type called into), and alone in an interface method's
 * (into). A slice type after it, [, must be []: into[T] is a type's
 * instance. Elsewhere into is a name. */
static int word_ahead(struct parser *p, const char *w, int named)
{
	struct lexer save = p->lx;
	struct token at = p->tok, t1, t2, t3;

	if (at.kind != T_IDENT || at.len != strlen(w) || memcmp(at.start, w, at.len) != 0)
		return 0;
	t1 = lex_next(&p->lx);
	t2 = lex_next(&p->lx);
	t3 = lex_next(&p->lx);
	p->lx = save;
	p->tok = at;
	if (t1.kind == K_MUT) /* keep mut ... */
		return named >= 0;
	if (named < 0) /* fn (into) m() */
		return t1.kind == T_RPAREN;
	if (named) /* into NAME TYPE */
		return t1.kind == T_IDENT && starts_type(t2.kind) && (t2.kind != T_LBRACK || t3.kind == T_RBRACK);
	return starts_type(t1.kind) && (t1.kind != T_LBRACK || t2.kind == T_RBRACK); /* into TYPE */
}

/* `nowait`: a word, not a keyword: the qualifier only
 * right before fn (nowait fn f) or { (nowait { }), a name elsewhere */
static int nowait_ahead(struct parser *p, enum tok_kind next)
{
	struct lexer save = p->lx;
	struct token at = p->tok, t1;

	if (at.kind != T_IDENT || at.len != 6 || memcmp(at.start, "nowait", 6) != 0)
		return 0;
	t1 = lex_next(&p->lx);
	p->lx = save;
	p->tok = at;
	return t1.kind == next;
}

/* nowait, noalloc, blocks and waits before fn, in any order (noalloc nowait
 * fn): the qualifiers of a declaration, words and not keywords. qual_of
 * gives the one a token is (QU_*), or -1. blocks and waits are for a fn C.
 * only (what the C does to the scheduler); nowait and noalloc for a G
 * function with a body. */
enum { QU_NOWAIT, QU_NOALLOC, QU_BLOCKS, QU_WAITS, QU_N };

static int qual_of(const struct token *t)
{
	static const char *const names[QU_N] = { "nowait", "noalloc", "blocks", "waits" };
	int i;

	if (t->kind != T_IDENT)
		return -1;
	for (i = 0; i < QU_N; i++)
		if (t->len == strlen(names[i]) && memcmp(t->start, names[i], t->len) == 0)
			return i;
	return -1;
}

static int is_qual(const struct token *t)
{
	return qual_of(t) >= 0;
}

static int quals_ahead(struct parser *p)
{
	struct lexer save = p->lx;
	struct token at = p->tok, t = at;

	if (!is_qual(&at))
		return 0;
	while (is_qual(&t))
		t = lex_next(&p->lx);
	p->lx = save;
	p->tok = at;
	return t.kind == K_FN;
}

static int into_ahead(struct parser *p, int named)
{
	return word_ahead(p, "into", named);
}

/* `keep` (stage D): the function may store the parameter, or what it
 * reaches, where it outlives the call, or return it; a mark where into is
 * (not alone: fn (keep) isn't one), before mut or into: keep mut x &T */
static int keep_ahead(struct parser *p, int named)
{
	return named >= 0 && word_ahead(p, "keep", named);
}

/* ---- types ---- */

static int starts_type(enum tok_kind k)
{
	return k == T_IDENT || k == T_AMP || k == T_ANDAND || k == T_LBRACK ||
	       k == K_MAP || k == K_CHAN || k == T_QUESTION || k == T_NOT || k == K_FN || k == K_CONST;
}

static struct node *parse_type(struct parser *p);

/* [T, U]: type arguments */
static struct node *parse_targs(struct parser *p)
{
	struct node *head = NULL, **tail = &head;

	expect(p, T_LBRACK);
	do {
		*tail = parse_type(p);
		tail = &(*tail)->next;
	} while (accept(p, T_COMMA) && p->tok.kind != T_RBRACK);
	expect(p, T_RBRACK);
	return head;
}

/* [T, U: ordered]: type parameters, each a PARAM whose type is its constraint (or NULL) */
static struct node *parse_tparams(struct parser *p)
{
	struct node *head = NULL, **tail = &head;

	expect(p, T_LBRACK);
	do {
		struct token t = expect(p, T_IDENT);
		struct node *tp = mk(p, N_PARAM, &t);

		tp->param.name = text(p, &t);
		if (accept(p, T_COLON)) {
			struct token c = expect(p, T_IDENT);

			tp->param.type = mk(p, N_TNAME, &c);
			tp->param.type->ident.name = text(p, &c);
		}
		*tail = tp;
		tail = &tp->next;
	} while (accept(p, T_COMMA) && p->tok.kind != T_RBRACK);
	expect(p, T_RBRACK);
	return head;
}

/* At '[' after a name: is this Name[...]{, a generic struct literal? */
static int targs_lit_ahead(struct parser *p)
{
	struct lexer save = p->lx;
	struct token at = p->tok, t;
	int depth = 1, yes = 0;

	for (;;) {
		t = lex_next(&p->lx);
		if (t.kind == T_END)
			break;
		if (t.kind == T_LBRACK)
			depth++;
		else if (t.kind == T_RBRACK && --depth == 0) {
			yes = lex_next(&p->lx).kind == T_LBRACE;
			break;
		}
	}
	p->lx = save;
	p->tok = at;
	return yes;
}

static struct node *parse_type_(struct parser *p);
static int nowait_ahead(struct parser *p, enum tok_kind next);

static struct node *parse_type(struct parser *p)
{
	struct node *n;
	int nowait = nowait_ahead(p, K_FN); /* nowait fn(T) R: a function type that never waits */

	enter(p);
	if (nowait)
		advance(p);
	n = parse_type_(p);
	if (nowait)
		n->fn.nowait = 1;
	nest--;
	return n;
}

static struct node *parse_type_(struct parser *p)
{
	struct token t = p->tok;
	struct node *n;

	switch (t.kind) {
	case T_AMP:
		advance(p);
		n = mk(p, N_TPTR, &t);
		n->type.elem = parse_type(p);
		return n;
	case T_ANDAND: /* "&&T" lexes as one token: pointer to pointer */
		advance(p);
		n = mk(p, N_TPTR, &t);
		n->type.elem = mk(p, N_TPTR, &t);
		n->type.elem->type.elem = parse_type(p);
		return n;
	case T_LBRACK:
		advance(p);
		expect(p, T_RBRACK);
		n = mk(p, N_TSLICE, &t);
		n->type.elem = parse_type(p);
		return n;
	case K_FN: { /* fn(T, U) R; fn(mut T, U) R, fn (mut)(T) R, and into for mut */
		struct node **tail;
		int i = 0;

		advance(p);
		n = mk(p, N_TFN, &t);
		n->fn.marks = 1;
		tail = &n->fn.params;
		expect(p, T_LPAREN);
		if (keep_ahead(p, 0)) { /* fn(keep T, ...): the first parameter's */
			advance(p);
			n->fn.pkeep |= 1;
			i = -2;
		}
		if (p->tok.kind == K_MUT || (i != -2 && into_ahead(p, -1)) || into_ahead(p, 0)) {
			struct token mt = p->tok;
			int into = mt.kind == T_IDENT;

			advance(p);
			if (i != -2 && accept(p, T_RPAREN)) { /* fn (mut)(...): it may write what it is bound to; (into): store in it */
				n->fn.wctx = into ? 2 : 1;
				expect(p, T_LPAREN);
			} else {
				n->fn.pmut |= 1; /* fn(mut T, ...): the first parameter's */
				if (into)
					n->fn.pinto |= 1;
				i = -1;
				if (p->tok.kind == T_RPAREN) /* fn(keep mut) R: a mark with no type after it */
					unexpected(p, "type after the mark");
			}
		}
		if (i == -2)
			i = -1;
		while (p->tok.kind != T_RPAREN) {
			if (i != -1 && keep_ahead(p, 0)) {
				advance(p);
				if (i < 64)
					n->fn.pkeep |= 1ull << i;
			}
			if (i == -1) {
				i = 0;
			} else if (p->tok.kind == K_MUT || into_ahead(p, 0)) {
				int into = p->tok.kind == T_IDENT;

				advance(p);
				if (i < 64) {
					n->fn.pmut |= 1ull << i;
					if (into)
						n->fn.pinto |= 1ull << i;
				}
			}
			*tail = parse_type(p);
			tail = &(*tail)->next;
			i++;
			if (!accept(p, T_COMMA))
				break;
		}
		expect(p, T_RPAREN);
		if (starts_type(p->tok.kind))
			n->fn.ret = parse_type(p);
		return n;
	}
	case K_CHAN:
		advance(p);
		expect(p, T_LBRACK);
		n = mk(p, N_TCHAN, &t);
		n->type.elem = parse_type(p);
		expect(p, T_RBRACK);
		return n;
	case K_MAP:
		advance(p);
		expect(p, T_LBRACK);
		n = mk(p, N_TMAP, &t);
		n->type.key = parse_type(p);
		expect(p, T_RBRACK);
		n->type.elem = parse_type(p);
		return n;
	case T_QUESTION:
		advance(p);
		n = mk(p, N_TOPT, &t);
		n->type.elem = parse_type(p);
		return n;
	case K_CONST: /* gone (0.20.0): what isn't mut is read-only already */
		error_at(p, t.line, t.col, E0021, "'const' is gone from types: a parameter or binding without mut is read-only "
		         "already; drop it (gx fix does)");
	case T_NOT:
		advance(p);
		n = mk(p, N_TRES, &t);
		if (starts_type(p->tok.kind)) /* bare ! means !void */
			n->type.elem = parse_type(p);
		return n;
	case T_IDENT:
		advance(p);
		if (is_c(&t)) {
			struct token name;

			expect(p, T_DOT);
			name = expect(p, T_IDENT);
			n = mk(p, N_TCNAME, &t);
			n->ident.name = text(p, &name);
		} else {
			n = mk(p, N_TNAME, &t);
			n->ident.name = text(p, &t);
			if (accept(p, T_DOT)) { /* module.Name */
				struct token name = expect(p, T_IDENT);

				n->ident.mod = n->ident.name;
				n->ident.name = text(p, &name);
			}
			if (p->tok.kind == T_LBRACK) /* Name[T, U]: a generic struct's instance */
				n->ident.targs = parse_targs(p);
		}
		return n;
	default:
		break;
	}
	unexpected(p, "type");
	return NULL; /* not reached */
}

/* ---- expressions ---- */

/* ---- string interpolation ---- */

static const char *interp_end(const char *s);

/* s at the opening quote of a nested literal; returns its closing quote. */
static const char *skip_quoted(const char *s)
{
	char q = *s;

	for (s++; *s != q; s++) {
		if (*s == '\\')
			s++;
		else if (q == '"' && s[0] == '$' && s[1] == '{')
			s = interp_end(s + 2);
	}
	return s;
}

/* s just after "${"; returns the matching '}'. The lexer proved it exists. */
static const char *interp_end(const char *s)
{
	int depth = 1;

	for (;; s++) {
		if (*s == '"' || *s == '\'')
			s = skip_quoted(s);
		else if (*s == '{')
			depth++;
		else if (*s == '}' && --depth == 0)
			return s;
	}
}

/* `raw` as the "..." literal with the same bytes (escaped as needed; \r
 * dropped, as Go does), so everything after the parser sees one kind of
 * string literal */
static const char *cook_raw(struct parser *p, const struct token *t)
{
	size_t i, n = 0, cap = t->len * 4 + 3;
	char *buf = arena_alloc(p->a, cap);

	buf[n++] = '"';
	for (i = 1; i + 1 < t->len; i++) {
		unsigned char ch = (unsigned char)t->start[i];

		switch (ch) {
		case '\r': break;
		case '\n': buf[n++] = '\\'; buf[n++] = 'n'; break;
		case '\t': buf[n++] = '\\'; buf[n++] = 't'; break;
		case '"': buf[n++] = '\\'; buf[n++] = '"'; break;
		case '\\': buf[n++] = '\\'; buf[n++] = '\\'; break;
		case '$': buf[n++] = '\\'; buf[n++] = '$'; break;
		default:
			if (ch < 0x20 || ch == 0x7f)
				n += (size_t)snprintf(buf + n, cap - n, "\\x%02x", ch);
			else
				buf[n++] = (char)ch;
		}
	}
	buf[n++] = '"';
	buf[n] = '\0';
	return buf;
}

static int has_interp(const struct token *t)
{
	if (t->start[0] == '`')
		return 0;
	size_t i;

	for (i = 1; i + 1 < t->len; i++) {
		if (t->start[i] == '\\')
			i++;
		else if (t->start[i] == '$' && t->start[i + 1] == '{')
			return 1;
	}
	return 0;
}

/* A literal segment becomes an ordinary STR node (quotes restored). */
static struct node *lit_part(struct parser *p, const char *a, const char *b, int line, int col)
{
	size_t len = (size_t)(b - a);
	char *s = arena_alloc(p->a, len + 3);
	struct node *n = node_new(p->a, N_STR, line | p->fbits, col);

	s[0] = '"';
	memcpy(s + 1, a, len);
	s[len + 1] = '"';
	s[len + 2] = '\0';
	n->raw.text = s;
	return n;
}

static int digit(char ch)
{
	return ch >= '0' && ch <= '9';
}

/* Up to four digits (widths and precisions stay small). */
static int spec_num(struct parser *p, const char **s, const char *s0, int line, int col)
{
	int v = 0, k = 0;

	for (; digit(**s); (*s)++)
		if (++k > 4)
			error_at(p, line, col + (int)(*s - s0), E0022, "format width or precision too large (at most 9999)");
		else
			v = v * 10 + (**s - '0');
	return v;
}

/* ${x:spec}, spec = [-][0][width][.prec][verb]; s is the text after ':' at line:col. */
static struct node *parse_fmt(struct parser *p, struct node *x, const char *s, int line, int col)
{
	struct node *n = node_new(p->a, N_FMT, x->line, x->col);
	const char *s0 = s;

	n->fmt.expr = x;
	n->fmt.prec = -1;
	if (!*s)
		error_at(p, line, col - 1, E0023, "empty format spec after ':'");
	if (*s == '-') {
		n->fmt.left = 1;
		s++;
	}
	if (*s == '0') {
		n->fmt.zero = 1;
		s++;
		if (!digit(*s) || *s == '0')
			error_at(p, line, col + (int)(s - s0), E0024, "zero padding needs a width, e.g. :05");
	}
	if (n->fmt.left && n->fmt.zero)
		error_at(p, line, col, E0025, "'-' (left-align) and '0' (zero padding) can't be combined");
	n->fmt.width = spec_num(p, &s, s0, line, col);
	if (n->fmt.left && !n->fmt.width)
		error_at(p, line, col, E0026, "'-' (left-align) needs a width, e.g. :-10");
	if (*s == '.') {
		s++;
		if (!digit(*s))
			error_at(p, line, col + (int)(s - s0), E0027, "expected digits after '.' in format spec");
		n->fmt.prec = spec_num(p, &s, s0, line, col);
	}
	if (*s && strchr("dxXobfe", *s))
		n->fmt.verb = *s++;
	if (*s)
		error_at(p, line, col + (int)(s - s0),
		         E0028, "bad format spec (expected [-][0][width][.prec][verb], verb one of d x X o b f e)");
	return n;
}

/* Parses the text between ${ and } with a sub-parser positioned at line:col. */
/* The parser of an interpolation's expression is about 5 KB (names, open):
 * on the heap, not the stack (an error longjmps past the free: a few leak),
 * and it counts as 4 levels (the calls on the way down to it are deeper
 * than an expression's). */
static struct node *sub_expr(struct parser *p, const char *a, const char *b, int line, int col)
{
	struct parser *sp;
	struct node *e;
	const char *src = arena_strndup(p->a, a, (size_t)(b - a));

	enter_n(p, 4);
	sp = xrealloc(NULL, sizeof *sp);
#define sub (*sp)

	sub.a = p->a;
	sub.path = p->path;
	sub.allow_value = 0;
	sub.no_composite = 0;
	sub.fbits = p->fbits;
	sub.depth = 0;
	sub.prev_line = 0;
	sub.tests = p->tests;
	sub.lits_tail = p->lits_tail; /* literals in it are lifted with the others */
	sub.nnames = p->nnames;
	memcpy(sub.names, p->names, (size_t)p->nnames * sizeof *p->names);
	memset(&sub.tok, 0, sizeof sub.tok);
	sub.tok.kind = T_SEMI;
	lex_init_at(&sub.lx, p->path, src, line, col);
	advance(&sub);
	if (sub.tok.kind == T_END)
		error_at(p, line, col, E0029, "empty ${} in string");
	e = parse_expr(&sub);
	p->lits_tail = sub.lits_tail;
	if (sub.tok.kind == T_COLON) { /* the rest is a format spec, not tokens */
		const char *spec = sub.tok.start + 1;

		free(sp);
		nest -= 4;
		return parse_fmt(p, e, spec, line, col + (int)(spec - src));
	}
	accept(&sub, T_SEMI);
	if (sub.tok.kind != T_END)
		unexpected(&sub, "'}' to end the interpolation");
	free(sp);
	nest -= 4;
	return e;
#undef sub
}

static struct node *parse_interp(struct parser *p, const struct token *t)
{
	struct node *n = mk(p, N_INTERP, t), **tail = &n->interp.parts;
	const char *s = t->start + 1, *end = t->start + t->len - 1, *lit = s;

	while (s < end) {
		if (*s == '\\') {
			s += 2;
		} else if (s[0] == '$' && s[1] == '{') {
			const char *e0 = s + 2, *close = interp_end(e0);

			if (s > lit) {
				*tail = lit_part(p, lit, s, t->line, t->col + (int)(lit - t->start));
				tail = &(*tail)->next;
			}
			*tail = sub_expr(p, e0, close, t->line, t->col + (int)(e0 - t->start));
			tail = &(*tail)->next;
			s = lit = close + 1;
		} else {
			s++;
		}
	}
	if (end > lit)
		*tail = lit_part(p, lit, end, t->line, t->col + (int)(lit - t->start));
	return n;
}

/* ---- structs ---- */

/* Parentheses, call arguments and brackets lift the if/for-header restriction. */
static struct node *parse_nested(struct parser *p)
{
	int saved = p->no_composite;
	struct node *e;

	p->no_composite = 0;
	e = parse_expr(p);
	p->no_composite = saved;
	return e;
}

/* if/for headers: Name{...} is not a literal here (it would swallow the body). */
static struct node *parse_header(struct parser *p)
{
	int saved = p->no_composite;
	struct node *e;

	p->no_composite = 1;
	e = parse_expr(p);
	p->no_composite = saved;
	return e;
}

/* Name{field: value, ...}; a trailing comma is allowed (needed across lines). */
static struct node *parse_struct_lit(struct parser *p, const struct token *name)
{
	struct node *n = mk(p, N_SLIT, name), **tail = &n->slit.inits;
	int saved = p->no_composite;

	n->slit.name = text(p, name);
	if (p->tok.kind == T_DOT) { /* Enum.Variant{...} or module.Struct{...} */
		advance(p);
		n->slit.variant = text(p, &p->tok);
		expect(p, T_IDENT);
		if (p->tok.kind == T_DOT) { /* module.Enum.Variant{...} */
			advance(p);
			n->slit.mod = n->slit.name;
			n->slit.name = n->slit.variant;
			n->slit.variant = text(p, &p->tok);
			expect(p, T_IDENT);
		}
	}
	if (p->tok.kind == T_LBRACK) /* Name[T]{...} */
		n->slit.targs = parse_targs(p);
	expect(p, T_LBRACE);
	p->no_composite = 0;
	while (p->tok.kind != T_RBRACE) {
		struct token f = expect(p, T_IDENT);
		struct node *init = mk(p, N_FINIT, &f);

		init->finit.name = text(p, &f);
		expect(p, T_COLON);
		init->finit.value = parse_expr(p);
		*tail = init;
		tail = &init->next;
		if (!accept(p, T_COMMA))
			break;
	}
	if (p->tok.kind != T_RBRACE)
		unexpected_in(p, "'}'", HW_LIT);
	advance(p);
	p->no_composite = saved;
	return n;
}

/* struct Name { field type ... }  (fields end at newline or ';')
 * struct C.name { ... }: C's `struct name`, with the fields G may read.
 * type C.name struct { ... }: the same for a C typedef name. */
static struct node *parse_struct(struct parser *p)
{
	struct token t = p->tok, name;
	struct node *n = mk(p, N_STRUCT, &t), **tail = &n->struct_.fields;

	if (accept(p, K_TYPE)) {
		if (!is_c(&p->tok))
			error_at(p, t.line, t.col, E0030, "type declarations are only for C typedefs: type C.name struct { ... } or type C.name fn(...)");
		n->struct_.c = 2;
	} else {
		expect(p, K_STRUCT);
		n->struct_.c = is_c(&p->tok);
	}
	if (n->struct_.c) {
		advance(p);
		expect(p, T_DOT);
	}
	name = expect(p, T_IDENT);
	if (n->struct_.c == 2 && p->tok.kind == K_FN) { /* type C.name fn(T, U) R: a C callback type */
		n->kind = N_CTYPE;
		n->param.name = text(p, &name);
		n->param.type = parse_type(p);
		return n;
	}
	if (n->struct_.c == 2)
		expect(p, K_STRUCT);
	n->struct_.name = text(p, &name);
	if (!n->struct_.c && p->tok.kind == T_LBRACK)
		n->struct_.tparams = parse_tparams(p);
	parse_fields(p, tail);
	if (!n->struct_.fields && !n->struct_.c)
		error_at(p, t.line, t.col, E0031, "struct %s needs at least one field", n->struct_.name);
	return n;
}

/* { field type ... } (fields end at newline or ';') */
static void parse_fields(struct parser *p, struct node **tail)
{
	expect(p, T_LBRACE);
	for (;;) {
		struct token f;
		struct node *field;

		while (accept(p, T_SEMI)) {
		}
		if (p->tok.kind == T_RBRACE)
			break;
		f = expect(p, T_IDENT);
		field = mk(p, N_PARAM, &f);
		field->param.name = text(p, &f);
		field->param.type = parse_type(p);
		*tail = field;
		tail = &field->next;
		if (p->tok.kind != T_SEMI && p->tok.kind != T_RBRACE)
			unexpected(p, "newline or ';' after field");
	}
	expect(p, T_RBRACE);
}

/* enum Name { Variant [{ field type ... }] ... }: a sum type */
static struct node *parse_enum(struct parser *p)
{
	struct token t = expect(p, K_ENUM), name = expect(p, T_IDENT);
	struct node *n = mk(p, N_ENUM, &t), **tail = &n->enum_.variants;

	n->enum_.name = text(p, &name);
	expect(p, T_LBRACE);
	for (;;) {
		struct token vt;
		struct node *v;

		while (accept(p, T_SEMI)) {
		}
		if (p->tok.kind == T_RBRACE)
			break;
		vt = expect(p, T_IDENT);
		v = mk(p, N_STRUCT, &vt);
		v->struct_.name = text(p, &vt);
		if (p->tok.kind == T_LBRACE)
			parse_fields(p, &v->struct_.fields);
		*tail = v;
		tail = &v->next;
		if (p->tok.kind != T_SEMI && p->tok.kind != T_RBRACE)
			unexpected(p, "newline or ';' after variant");
	}
	expect(p, T_RBRACE);
	if (!n->enum_.variants)
		error_at(p, t.line, t.col, E0032, "enum %s needs at least one variant", n->enum_.name);
	return n;
}

/* The type of []u8.zero(n) parses as []u8 of the qualified name u8.zero:
 * is the innermost element type such a name? */
static struct node *zero_leaf(struct node *t)
{
	while (t->kind == N_TSLICE || t->kind == N_TPTR || t->kind == N_TOPT || t->kind == N_TMAP)
		t = t->type.elem;
	return t->kind == N_TNAME && t->ident.mod && !t->ident.targs && strcmp(t->ident.name, "zero") == 0 ? t : NULL;
}

static int zero_ahead(struct node *t)
{
	return zero_leaf(t) != NULL;
}

/* []u8.zero -> the field zero of the bare type []u8 */
static struct node *unpeel_zero(struct parser *p, struct node *n)
{
	struct node *leaf = zero_leaf(n->alit.type), *f = mk_at(p, N_FIELD, n);

	leaf->ident.name = leaf->ident.mod;
	leaf->ident.mod = NULL;
	f->field.base = n;
	f->field.name = "zero";
	f->field.nline = leaf->line;
	f->field.ncol = leaf->col;
	return f;
}

/* [a, b, c]  or  []T{a, b}  (the typed form also spells the empty slice) */
static struct node *parse_array_lit(struct parser *p)
{
	struct token t = expect(p, T_LBRACK);
	struct node *n = mk(p, N_ALIT, &t), **tail = &n->alit.elems;
	enum tok_kind close = T_RBRACK;
	int saved = p->no_composite;

	if (accept(p, T_RBRACK)) {
		n->alit.type = parse_type(p);
		if (p->tok.kind == T_DOT || (p->tok.kind == T_LPAREN && zero_ahead(n->alit.type))) {
			n->alit.bare = 1; /* []T.zero(n): the postfix loop reads .zero(n) */
			return p->tok.kind == T_DOT ? n : unpeel_zero(p, n);
		}
		expect(p, T_LBRACE);
		close = T_RBRACE;
	}
	p->no_composite = 0;
	while (p->tok.kind != close) {
		*tail = parse_expr(p);
		tail = &(*tail)->next;
		if (!accept(p, T_COMMA))
			break;
	}
	expect(p, close);
	p->no_composite = saved;
	return n;
}

/* list[T]{a, b, c}: a new list (an array literal with list set; type: T) */
static struct node *parse_list_lit(struct parser *p, const struct token *name)
{
	struct node *n = mk(p, N_ALIT, name), *targs, **tail = &n->alit.elems;
	int saved = p->no_composite;

	targs = parse_targs(p);
	if (targs->next)
		error_at(p, name->line, name->col, E0033, "list takes one type argument: list[T]{...}");
	n->alit.type = targs;
	n->alit.list = 1;
	expect(p, T_LBRACE);
	p->no_composite = 0;
	while (p->tok.kind != T_RBRACE) {
		*tail = parse_expr(p);
		tail = &(*tail)->next;
		if (!accept(p, T_COMMA))
			break;
	}
	expect(p, T_RBRACE);
	p->no_composite = saved;
	return n;
}

/* map[K]V{k: v, ...}; a trailing comma is allowed (needed across lines). */
static struct node *parse_map_lit(struct parser *p)
{
	struct token t = p->tok;
	struct node *n = mk(p, N_MLIT, &t), **kt = &n->mlit.keys, **vt = &n->mlit.vals;
	int saved = p->no_composite;

	n->mlit.type = parse_type(p);
	expect(p, T_LBRACE);
	p->no_composite = 0;
	while (p->tok.kind != T_RBRACE) {
		*kt = parse_expr(p);
		kt = &(*kt)->next;
		expect(p, T_COLON);
		*vt = parse_expr(p);
		vt = &(*vt)->next;
		if (!accept(p, T_COMMA))
			break;
	}
	expect(p, T_RBRACE);
	p->no_composite = saved;
	return n;
}

/* At '.' after an identifier: is this a.b{ or a.b.c{ (Enum.Variant{,
 * module.Struct{, module.Enum.Variant{)? */
static int variant_lit_ahead(struct parser *p)
{
	struct lexer save = p->lx;
	struct token dot = p->tok, t;
	int parts = 1, yes = 0;

	for (;;) {
		t = lex_next(&p->lx);
		if (t.kind != T_IDENT || ++parts > 3)
			break;
		t = lex_next(&p->lx);
		if (t.kind == T_LBRACK) { /* m.Name[T]{ */
			int depth = 1;

			while (depth > 0 && t.kind != T_END) {
				t = lex_next(&p->lx);
				depth += t.kind == T_LBRACK ? 1 : t.kind == T_RBRACK ? -1 : 0;
			}
			t = lex_next(&p->lx);
			yes = t.kind == T_LBRACE;
			break;
		}
		if (t.kind == T_LBRACE) {
			yes = 1;
			break;
		}
		if (t.kind != T_DOT)
			break;
	}
	p->lx = save;
	p->tok = dot;
	return yes;
}

static struct node *parse_cond(struct parser *p);

static void parse_fn_rest(struct parser *p, struct node *n, int is_cfn, const struct token *t);

/* fn(params) R { body } as a value: a function of its own, named after
 * where it is (a name no program can write), lifted to the top level after
 * the declaration it is in; the expression becomes that name. It captures
 * nothing: its body sees what any function sees. */
static struct node *parse_fn_lit(struct parser *p)
{
	struct token t = p->tok;
	struct node *n, *ref;
	int line = t.line, col = t.col, saved = p->no_composite, outer = p->nnames, i;
	char buf[64];

	if (!p->lits_tail)
		error_at(p, t.line, t.col, E0034, "a function literal can only be inside a function");
	advance(p);
	n = mk(p, N_FN, &t);
	p->no_composite = 0;
	parse_fn_rest(p, n, 0, &t);
	p->no_composite = saved;
	snprintf(buf, sizeof buf, "fn literal (%d:%d)", line, col);
	n->fn.name = arena_strndup(p->a, buf, strlen(buf));
	n->fn.lit = 1;
	n->fn.outer = arena_alloc(p->a, (size_t)(outer + 1) * sizeof *n->fn.outer);
	for (i = 0; i < outer; i++)
		n->fn.outer[i] = p->names[i];
	n->fn.outer[outer] = NULL;
	p->nnames = outer; /* its parameters are its own */
	*p->lits_tail = n;
	p->lits_tail = &n->next;
	ref = mk(p, N_IDENT, &t);
	ref->ident.name = n->fn.name;
	return ref;
}

static struct node *parse_match(struct parser *p, int value);

static struct node *parse_primary(struct parser *p)
{
	struct token t = p->tok;
	struct node *n;

	switch (t.kind) {
	case K_FN:
		return parse_fn_lit(p);
	case T_IDENT:
		advance(p);
		if (p->tok.kind == T_LBRACE && !p->no_composite)
			return parse_struct_lit(p, &t);
		if (p->tok.kind == T_DOT && !p->no_composite && variant_lit_ahead(p))
			return parse_struct_lit(p, &t);
		if (p->tok.kind == T_LBRACK && !p->no_composite && targs_lit_ahead(p)) {
			if (t.len == 4 && memcmp(t.start, "list", 4) == 0)
				return parse_list_lit(p, &t);
			return parse_struct_lit(p, &t);
		}
		n = mk(p, N_IDENT, &t);
		n->ident.name = text(p, &t);
		return n;
	case T_STRING:
		if (has_interp(&t)) {
			advance(p);
			return parse_interp(p, &t);
		}
		/* fall through */
	case T_INT:
	case T_FLOAT:
	case T_CHAR:
		advance(p);
		n = mk(p, t.kind == T_INT ? N_INT : t.kind == T_FLOAT ? N_FLOAT :
		          t.kind == T_STRING ? N_STR : N_CHAR, &t);
		n->raw.text = t.kind == T_STRING && t.start[0] == '`' ? cook_raw(p, &t) : text(p, &t);
		return n;
	case K_NONE:
		advance(p);
		return mk(p, N_NONE, &t);
	case K_TRUE:
	case K_FALSE:
		advance(p);
		n = mk(p, N_BOOL, &t);
		n->bool_.value = t.kind == K_TRUE;
		return n;
	case T_LBRACK:
		return parse_array_lit(p);
	case K_MAP:
		return parse_map_lit(p);
	case K_IF:
		return parse_cond(p);
	case K_MATCH: /* match as an expression: one expression per arm */
		return parse_match(p, 1);
	case K_CHAN:          /* chan[T](cap): a channel */
	case T_QUESTION: { /* ?&T(x): a typed nullable pointer, e.g. ?&C.FILE(none) */
		struct node *ty = parse_type(p);

		n = mk(p, N_CALL, &t);
		n->call.callee = ty;
		expect(p, T_LPAREN);
		n->call.args = parse_nested(p);
		expect(p, T_RPAREN);
		return n;
	}
	case T_LPAREN:
		advance(p);
		n = parse_nested(p);
		expect(p, T_RPAREN);
		return n;
	default:
		break;
	}
	unexpected(p, "expression");
	return NULL; /* not reached */
}

/* At '[' after e: type arguments for sure? A name (f, m.f) followed by
 * brackets holding a comma at the top (an index never does) or starting
 * with what only a type starts with. f[x] alone stays an index: the checker
 * reads it as a type argument if f is a generic function. */
static int targs_ahead(struct parser *p, const struct node *e)
{
	struct lexer save = p->lx;
	struct token at = p->tok, t;
	int depth = 1, yes = 0, first = 1;

	if (!(e->kind == N_IDENT && !e->ident.targs) &&
	    !(e->kind == N_FIELD && e->field.base->kind == N_IDENT && !e->field.targs))
		return 0;
	for (;;) {
		t = lex_next(&p->lx);
		if (first && (t.kind == T_LBRACK || t.kind == T_QUESTION || t.kind == K_MAP || t.kind == K_CHAN || t.kind == K_FN ||
		              t.kind == T_NOT || t.kind == T_ANDAND)) {
			yes = 1;
			break;
		}
		first = 0;
		if (t.kind == T_END || t.kind == T_SEMI)
			break;
		if (t.kind == T_LBRACK || t.kind == T_LPAREN || t.kind == T_LBRACE)
			depth++;
		else if (t.kind == T_RBRACK || t.kind == T_RPAREN || t.kind == T_RBRACE) {
			if (--depth == 0)
				break;
		} else if (t.kind == T_COMMA && depth == 1) {
			yes = 1;
			break;
		}
	}
	p->lx = save;
	p->tok = at;
	return yes;
}

static struct node *parse_postfix(struct parser *p)
{
	struct node *e = parse_primary(p);
	int chain = 0; /* postfixes so far: a.b.c nests to the left */

	for (;;) {
		struct node *n;

		enter(p);
		chain++;
		if (accept(p, T_LPAREN)) {
			struct node **tail;

			n = mk_at(p, N_CALL, e);
			n->call.callee = e;
			tail = &n->call.args;
			while (p->tok.kind != T_RPAREN) {
				*tail = parse_nested(p);
				tail = &(*tail)->next;
				if (!accept(p, T_COMMA))
					break;
			}
			expect(p, T_RPAREN);
		} else if (p->tok.kind == T_LBRACK && targs_ahead(p, e)) { /* f[T, U], m.f[T]: type arguments */
			if (e->kind == N_IDENT)
				e->ident.targs = parse_targs(p);
			else
				e->field.targs = parse_targs(p);
			continue;
		} else if (accept(p, T_LBRACK)) {
			struct node *lo = NULL;

			if (p->tok.kind != T_DOTDOT && p->tok.kind != T_RBRACK) /* c[]: a cell's value, no index */
				lo = parse_nested(p);
			if (accept(p, T_DOTDOT)) {
				n = mk_at(p, N_SLICE, e);
				n->slice.base = e;
				n->slice.lo = lo;
				if (p->tok.kind != T_RBRACK)
					n->slice.hi = parse_nested(p);
			} else {
				n = mk_at(p, N_INDEX, e);
				n->index.base = e;
				n->index.index = lo;
			}
			expect(p, T_RBRACK);
		} else if (accept(p, T_QUESTION)) {
			n = mk_at(p, N_PROP, e);
			n->unary.operand = e;
		} else if (p->tok.kind == K_OR) {
			advance(p);
			n = mk_at(p, N_OR, e);
			n->or_.expr = e;
			if (p->tok.kind == T_IDENT) { /* or e { }: the error named e */
				struct token name = p->tok;

				advance(p);
				n->or_.name = text(p, &name);
			}
			n->or_.block = parse_or_block(p);
		} else if (accept(p, T_DOT)) {
			struct token name = expect(p, T_IDENT);

			n = mk_at(p, N_FIELD, e);
			n->field.base = e;
			n->field.name = text(p, &name);
			n->field.nline = name.line | p->fbits;
			n->field.ncol = name.col;
		} else {
			break;
		}
		e = n;
	}
	nest -= chain;
	return e;
}

static struct node *parse_unary(struct parser *p)
{
	struct token t = p->tok;

	if (t.kind == T_MINUS || t.kind == T_SUBW || t.kind == T_NOT || t.kind == T_TILDE ||
	    t.kind == T_AMP || t.kind == T_STAR) {
		struct node *n;

		advance(p);
		n = mk(p, N_UNARY, &t);
		n->unary.op = t.kind;
		enter(p);
		n->unary.operand = parse_unary(p);
		nest--;
		return n;
	}
	return parse_postfix(p);
}

/* Go's five levels; C's & vs == trap cannot happen. */
static int binary_prec(enum tok_kind k)
{
	switch (k) {
	case T_STAR: case T_MULW: case T_SLASH: case T_PERCENT:
	case T_SHL: case T_SHR: case T_AMP:
		return 5;
	case T_PLUS: case T_MINUS: case T_ADDW: case T_SUBW: case T_PIPE: case T_CARET:
		return 4;
	case T_EQ: case T_NE: case T_LT: case T_LE: case T_GT: case T_GE:
		return 3;
	case T_ANDAND:
		return 2;
	case T_OROR:
		return 1;
	default:
		return 0;
	}
}

static struct node *parse_binary(struct parser *p, int min)
{
	struct node *lhs = parse_unary(p);
	int chain = 0; /* operators so far: the tree nests to the left */

	for (;;) {
		enum tok_kind op = p->tok.kind;
		int prec = binary_prec(op);
		struct node *n;

		if (prec == 0 || prec < min)
			break;
		advance(p);
		enter(p);
		chain++;
		n = mk_at(p, N_BINARY, lhs);
		n->bin.op = op;
		n->bin.lhs = lhs;
		n->bin.rhs = parse_binary(p, prec + 1);
		lhs = n;
	}
	nest -= chain;
	return lhs;
}

static struct node *parse_expr(struct parser *p)
{
	struct node *e;

	enter(p);
	e = parse_binary(p, 1);
	nest--;
	return e;
}

/* ---- statements ---- */

static int is_lvalue(const struct node *e)
{
	return e->kind == N_IDENT || e->kind == N_INDEX || e->kind == N_FIELD ||
	       (e->kind == N_UNARY && e->unary.op == T_STAR);
}

static int is_assign_op(enum tok_kind k)
{
	return k == T_ASSIGN || k == T_ADD_ASSIGN || k == T_SUB_ASSIGN ||
	       k == T_MUL_ASSIGN || k == T_DIV_ASSIGN || k == T_MOD_ASSIGN ||
	       k == T_ADDW_ASSIGN || k == T_SUBW_ASSIGN || k == T_MULW_ASSIGN ||
	       k == T_AND_ASSIGN || k == T_OR_ASSIGN || k == T_XOR_ASSIGN || k == T_SHL_ASSIGN || k == T_SHR_ASSIGN;
}

/* what a habit from another language says when it is an expression statement:
 * `while c {`, `var x = 1`, `let x = 1`, `xs << v` */
static const char *stmt_hint(const struct node *e)
{
	if (e->kind == N_IDENT) {
		const char *s = e->ident.name;

		if (strcmp(s, "while") == 0)
			return "G has one loop keyword: for cond { }, or for { } to run until break";
		if (strcmp(s, "var") == 0 || strcmp(s, "let") == 0)
			return "declare with :=: x := 1, or mut x := 1 for one that changes";
	}
	if (e->kind == N_BINARY && e->bin.op == T_SHL)
		return "to add to a list, call xs.push(v)";
	return NULL;
}

/* x := e | lvalue op= e | lvalue++ | call */
static struct node *parse_simple(struct parser *p)
{
	struct node *e = parse_expr(p), *n;
	struct token t = p->tok;

	if (t.kind == T_DECLARE) {
		if (e->kind != N_IDENT)
			error_at(p, t.line, t.col, E0035, "left side of := must be a name");
		advance(p);
		n = mk_at(p, N_LET, e);
		n->let.name = e->ident.name;
		n->let.name_col = e->col;
		n->let.value = parse_expr(p);
		declared(p, n->let.name);
		return n;
	}
	if (is_assign_op(t.kind) || t.kind == T_INC || t.kind == T_DEC) {
		if (!is_lvalue(e))
			error_at(p, t.line, t.col, E0036, "left side is not assignable");
		advance(p);
		if (t.kind == T_INC || t.kind == T_DEC) {
			n = mk_at(p, N_INCDEC, e);
			n->unary.op = t.kind;
			n->unary.operand = e;
		} else {
			n = mk_at(p, N_ASSIGN, e);
			n->bin.op = t.kind;
			n->bin.lhs = e;
			n->bin.rhs = parse_expr(p);
		}
		return n;
	}
	if (t.kind == T_COLON)
		error_at(p, t.line, t.col, E0037, "unexpected ':' (a struct literal in an if/for header needs parentheses)");
	if (e->kind != N_CALL && e->kind != N_PROP && e->kind != N_OR && !p->allow_value) {
		const char *h = stmt_hint(e);

		error_at(p, e->line, e->col, E0038, "expression statement must be a call%s%s%s", h ? " (" : "", h ? h : "",
		         h ? ")" : "");
	}
	return e;
}

static struct node *parse_block(struct parser *p)
{
	struct token t = expect(p, T_LBRACE);
	struct node *n = mk(p, N_BLOCK, &t);
	struct node **tail = &n->block.stmts;
	int saved = p->allow_value;

	enter(p);
	p->allow_value = 0;
	for (;;) {
		struct node *s;

		while (accept(p, T_SEMI)) {
		}
		if (p->tok.kind == T_RBRACE || p->tok.kind == T_END)
			break;
		if ((s = stmt_or_skip(p))) {
			*tail = s;
			tail = &s->next;
		}
	}
	expect(p, T_RBRACE);
	p->allow_value = saved;
	nest--;
	return n;
}

static int is_bare_value(const struct node *s)
{
	return s->kind >= N_IDENT && s->kind != N_CALL && s->kind != N_PROP && s->kind != N_OR;
}

/* Like a block, but its last statement may be a bare value: or { 0 }. */
static struct node *parse_or_block(struct parser *p)
{
	struct token t = expect(p, T_LBRACE);
	struct node *n = mk(p, N_BLOCK, &t), *s;
	struct node **tail = &n->block.stmts;
	int saved = p->allow_value;

	for (;;) {
		while (accept(p, T_SEMI)) {
		}
		if (p->tok.kind == T_RBRACE || p->tok.kind == T_END)
			break;
		p->allow_value = 1;
		if ((s = stmt_or_skip(p))) {
			*tail = s;
			tail = &s->next;
		}
		p->allow_value = 0;
	}
	expect(p, T_RBRACE);
	p->allow_value = saved;
	for (s = n->block.stmts; s && s->next; s = s->next)
		if (is_bare_value(s))
			error_at(p, s->line, s->col, E0039, "only the last statement of an or block can be a value");
	return n;
}

static struct node *parse_if(struct parser *p)
{
	struct token t = expect(p, K_IF);
	struct node *n = mk(p, N_IF, &t);

	n->if_.cond = parse_header(p);
	if (p->tok.kind == T_DECLARE) { /* if v := opt { }: v is opt's value, in the first block */
		struct node *b;

		if (n->if_.cond->kind != N_IDENT)
			error_at(p, p->tok.line, p->tok.col, E0035, "left side of := must be a name");
		b = mk_at(p, N_LET, n->if_.cond);
		b->let.name = n->if_.cond->ident.name;
		advance(p);
		n->if_.bind = b;
		n->if_.cond = parse_header(p);
		declared(p, b->let.name);
	}
	n->if_.then = parse_block(p);
	if (accept(p, K_ELSE)) {
		enter(p); /* else if nests */
		n->if_.els = p->tok.kind == K_IF ? parse_if(p) : parse_block(p);
		nest--;
	}
	return n;
}

/* for {} | for cond {} | for i in lo..hi {} */
static struct node *parse_for(struct parser *p)
{
	struct token t = expect(p, K_FOR);
	struct node *n = mk(p, N_FOR, &t);

	if (p->tok.kind != T_LBRACE && p->tok.kind != K_POOL) {
		int is_mut = accept(p, K_MUT); /* for mut x in xs */
		struct node *e = parse_header(p);

		if (p->tok.kind == K_IN || p->tok.kind == T_COMMA) {
			struct node *coll;
			const char *idx = NULL;

			if (e->kind != N_IDENT)
				error_at(p, e->line, e->col, E0040, "for-in loop variable must be a name");
			n->for_.vline = e->line;
			n->for_.vcol = e->col;
			if (accept(p, T_COMMA)) {
				struct token x;

				if (is_mut)
					error_at(p, e->line, e->col, E0041, "mut goes on the element: for i, mut x in xs");
				is_mut = accept(p, K_MUT);
				x = expect(p, T_IDENT);
				idx = e->ident.name;
				n->for_.var = text(p, &x);
				n->for_.vline = x.line | p->fbits;
				n->for_.vcol = x.col;
				declared(p, idx);
			} else {
				n->for_.var = e->ident.name;
			}
			n->for_.is_mut = is_mut;
			declared(p, n->for_.var);
			expect(p, K_IN);
			coll = parse_header(p);
			if (accept(p, T_DOTDOT)) {
				if (idx)
					error_at(p, e->line, e->col, E0042, "a range loop has one variable, not two ('%s', '%s'): for i in a..b", idx, n->for_.var);
				n->for_.lo = coll;
				n->for_.hi = parse_header(p);
			} else {
				n->for_.idx = idx;
				n->for_.coll = coll;
			}
		} else {
			if (is_mut)
				error_at(p, e->line, e->col, E0043, "mut goes on a loop's element: for mut x in xs");
			n->for_.cond = e;
			if (p->tok.kind == T_DECLARE || p->tok.kind == T_ASSIGN || (p->tok.kind == T_SEMI && p->tok.len))
				unexpected_in(p, "'{'", HW_FOR); /* for i := 0; i < n; i++ { */
		}
	}
	if (p->tok.kind == K_POOL) { /* for ... pool { }: each iteration in its own pool, as for ... { pool { } } */
		struct token pt = p->tok;
		struct node *pool, *outer;

		advance(p);
		pool = mk(p, N_POOL, &pt);
		pool->pool_.body = parse_block(p);
		outer = mk(p, N_BLOCK, &pt);
		outer->block.stmts = pool;
		n->for_.body = outer;
		return n;
	}
	n->for_.body = parse_block(p);
	return n;
}

/* A branch of an if expression or an arm of a match expression: one
 * expression, or one that leaves instead of giving a value (return,
 * break, continue; panic(...) and exit(...) are calls already). */
static struct node *parse_value_arm(struct parser *p)
{
	if (p->tok.kind == K_RETURN || p->tok.kind == K_BREAK || p->tok.kind == K_CONTINUE)
		return parse_stmt(p);
	return parse_nested(p);
}

/* if c { a } else { b } as an expression: one expression per branch, else required */
static struct node *parse_cond(struct parser *p)
{
	struct token t = expect(p, K_IF);
	struct node *n = mk(p, N_COND, &t);

	n->if_.cond = parse_header(p);
	expect(p, T_LBRACE);
	n->if_.then = parse_value_arm(p);
	accept(p, T_SEMI);
	expect(p, T_RBRACE);
	if (!accept(p, K_ELSE))
		unexpected(p, "else (an if expression needs both branches)");
	if (p->tok.kind == K_IF) {
		enter(p);
		n->if_.els = parse_cond(p);
		nest--;
	} else {
		expect(p, T_LBRACE);
		n->if_.els = parse_value_arm(p);
		accept(p, T_SEMI);
		expect(p, T_RBRACE);
	}
	return n;
}

/* match x { pat, pat { ... } ... else { ... } } */
/* match x { arms }; as an expression (value: 1), each arm one expression in
 * braces, and the node's aux 1 */
static struct node *parse_match(struct parser *p, int value)
{
	struct token t = expect(p, K_MATCH);
	struct node *n = mk(p, N_MATCH, &t), **tail = &n->match.arms;

	n->aux = value;

	n->match.expr = parse_header(p);
	expect(p, T_LBRACE);
	for (;;) {
		struct node *arm, **pt;

		while (accept(p, T_SEMI)) {
		}
		if (p->tok.kind == T_RBRACE)
			break;
		arm = mk(p, N_ARM, &p->tok);
		pt = &arm->arm.pats;
		if (accept(p, K_ELSE)) {
			arm->arm.is_else = 1;
		} else {
			for (;;) {
				*pt = parse_header(p);
				pt = &(*pt)->next;
				if (!accept(p, T_COMMA))
					break;
			}
		}
		if (value) {
			expect(p, T_LBRACE);
			arm->arm.body = parse_value_arm(p);
			accept(p, T_SEMI);
			if (p->tok.kind != T_RBRACE)
				error_at(p, p->tok.line, p->tok.col, E0044, "an arm of a match expression holds one expression "
				         "(statements go in a match statement)");
			expect(p, T_RBRACE);
		} else {
			arm->arm.body = parse_block(p);
		}
		*tail = arm;
		tail = &arm->next;
		if (p->tok.kind != T_SEMI && p->tok.kind != T_RBRACE)
			unexpected(p, "newline or ';' after match arm");
	}
	expect(p, T_RBRACE);
	return n;
}

/* x { } or x? after a statement that is a result (taskgroup, select) */
static struct node *parse_result_tail(struct parser *p, struct node *n)
{
	if (accept(p, T_QUESTION)) {
		struct node *q = mk_at(p, N_PROP, n);

		q->unary.operand = n;
		return q;
	}
	if (p->tok.kind == K_OR) {
		struct node *q;

		advance(p);
		q = mk_at(p, N_OR, n);
		q->or_.expr = n;
		if (p->tok.kind == T_IDENT) { /* or e { }: the error named e */
			struct token name = p->tok;

			advance(p);
			q->or_.name = text(p, &name);
		}
		q->or_.block = parse_or_block(p);
		return q;
	}
	return n;
}

/* select { v := ch.recv() { } ch.send(x) { } after ms { } default { } } */
static struct node *parse_select(struct parser *p)
{
	struct token t = expect(p, K_SELECT);
	struct node *n = mk(p, N_SELECT, &t), **tail = &n->match.arms;

	expect(p, T_LBRACE);
	for (;;) {
		struct node *arm, *e;

		while (accept(p, T_SEMI)) {
		}
		if (p->tok.kind == T_RBRACE)
			break;
		arm = mk(p, N_ARM, &p->tok);
		e = parse_header(p);
		if (p->tok.kind == T_DECLARE) { /* v := ch.recv() */
			struct node *b;

			if (e->kind != N_IDENT)
				error_at(p, p->tok.line, p->tok.col, E0035, "left side of := must be a name");
			b = mk_at(p, N_LET, e);
			b->let.name = e->ident.name;
			b->let.name_col = e->col;
			advance(p);
			b->let.value = parse_header(p);
			declared(p, b->let.name);
			arm->arm.pats = b;
		} else if (e->kind == N_IDENT && !e->ident.targs && strcmp(e->ident.name, "default") == 0 &&
		           p->tok.kind == T_LBRACE) {
			arm->arm.is_else = 1;
		} else if (e->kind == N_IDENT && !e->ident.targs && strcmp(e->ident.name, "after") == 0 &&
		           p->tok.kind != T_LBRACE) {
			arm->arm.is_else = 2;
			arm->arm.pats = parse_header(p);
		} else {
			arm->arm.pats = e;
		}
		arm->arm.body = parse_block(p);
		*tail = arm;
		tail = &arm->next;
		if (p->tok.kind != T_SEMI && p->tok.kind != T_RBRACE)
			unexpected(p, "newline or ';' after select arm");
	}
	expect(p, T_RBRACE);
	return parse_result_tail(p, n);
}

static struct node *parse_stmt(struct parser *p)
{
	struct token t = p->tok;
	struct node *n;

	if (nowait_ahead(p, T_LBRACE)) { /* nowait { }: no other task runs while it does */
		advance(p);
		n = parse_block(p);
		n->block.nowait = 1;
		return n;
	}
	switch (t.kind) {
	case K_MATCH:
		return parse_match(p, 0);
	case K_SELECT:
		return parse_select(p);
	case K_MUT: {
		struct token name;

		advance(p);
		name = expect(p, T_IDENT);
		expect(p, T_DECLARE);
		n = mk(p, N_LET, &t);
		n->let.name = text(p, &name);
		n->let.name_col = name.col;
		n->let.is_mut = 1;
		n->let.value = parse_expr(p);
		declared(p, n->let.name);
		return n;
	}
	case K_POOL:
	case K_GROUP:
		advance(p);
		n = mk(p, t.kind == K_POOL ? N_POOL : N_GROUP, &t);
		if (t.kind == K_POOL && p->tok.kind == K_FOR)
			error_at(p, p->tok.line, p->tok.col, E0084, "pool goes at the end of a loop's head: for x in xs pool { }");
		if (t.kind == K_GROUP && accept(p, T_LPAREN)) { /* taskgroup(timeout[, grace]) */
			n->pool_.timeout = parse_expr(p);
			if (accept(p, T_COMMA))
				n->pool_.grace = parse_expr(p);
			expect(p, T_RPAREN);
		}
		n->pool_.body = parse_block(p);
		if (t.kind == K_GROUP) /* taskgroup { }? or taskgroup { } or { }: its first failure */
			return parse_result_tail(p, n);
		return n;
	case K_SPAWN:
		advance(p);
		n = mk(p, N_SPAWN, &t);
		n->defer_.body = parse_expr(p);
		return n;
	case K_DEFER:
		advance(p);
		n = mk(p, N_DEFER, &t);
		n->defer_.body = parse_stmt(p);
		return n;
	case K_IF:
		return parse_if(p);
	case K_FOR:
		return parse_for(p);
	case K_RETURN:
		advance(p);
		n = mk(p, N_RETURN, &t);
		if (p->tok.kind != T_SEMI && p->tok.kind != T_RBRACE)
			n->return_.value = parse_expr(p);
		return n;
	case K_BREAK:
	case K_CONTINUE:
		advance(p);
		return mk(p, t.kind == K_BREAK ? N_BREAK : N_CONTINUE, &t);
	case T_CBLOCK:
		error_at(p, t.line, t.col, E0082, "a C { } block goes at the top level, not in a function: put the C in a "
		         "top-level block and declare the function with fn C.");
		advance(p);
		return mk(p, N_BLOCK, &t);
	case T_LBRACE:
		return parse_block(p);
	default:
		return parse_simple(p);
	}
}

/* ---- declarations ---- */

static int lib_char(char ch, int first)
{
	if ((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == '_')
		return 1;
	return !first && (ch == '.' || ch == '+' || ch == '-');
}

/* #link NAME: a library the program needs (-lNAME). The token is the whole line. */
static struct node *parse_link(struct parser *p, const struct token *t)
{
	const char *s = t->start + 5, *end = t->start + t->len, *b; /* after "#link" */
	struct node *n = mk(p, N_LINK, t);

	while (s < end && (*s == ' ' || *s == '\t'))
		s++;
	b = s;
	while (s < end && lib_char(*s, s == b))
		s++;
	if (s == b)
		error_at(p, t->line, t->col, E0045, "#link needs a library name, e.g. #link sqlite3");
	n->raw.text = arena_strndup(p->a, b, (size_t)(s - b));
	while (s < end && (*s == ' ' || *s == '\t' || *s == '\r'))
		s++;
	if (s < end && !(s + 1 < end && s[0] == '/' && s[1] == '/'))
		error_at(p, t->line, t->col, E0046, "unexpected text '%.*s' after #link %s", (int)(end - s), s, n->raw.text);
	return n;
}

/* #stdout full|line|none: how the program buffers stdout (default: line) */
/* #NAME VALUE, a setting of the program (the checker keeps it to the main
 * file, once): #stdout full|line|none (stdout's buffering), #taskstack SIZE (a
 * task's stack: bytes, or a number and K, M or G; 64K to 1G, kept in bytes
 * as text), #maphash adaptive|sip|fast (the hash of maps). The token is the
 * whole line. */
static struct node *parse_setting(struct parser *p, const struct token *t)
{
	const char *s = t->start + 1, *end = t->start + t->len, *b;
	struct node *n = mk(p, N_SETTING, t);

	b = s;
	while (s < end && *s >= 'a' && *s <= 'z')
		s++;
	n->raw.name = arena_strndup(p->a, b, (size_t)(s - b));
	while (s < end && (*s == ' ' || *s == '\t'))
		s++;
	b = s;
	while (s < end && ((*s >= 'a' && *s <= 'z') || (*s >= 'A' && *s <= 'Z') || (*s >= '0' && *s <= '9')))
		s++;
	n->raw.text = arena_strndup(p->a, b, (size_t)(s - b));
	if (strcmp(n->raw.name, "stdout") == 0) {
		if (strcmp(n->raw.text, "full") != 0 && strcmp(n->raw.text, "line") != 0 && strcmp(n->raw.text, "none") != 0)
			error_at(p, t->line, t->col, E0047, "#stdout takes full, line or none, not '%s'", n->raw.text);
	} else if (strcmp(n->raw.name, "maphash") == 0) {
		if (strcmp(n->raw.text, "sip") != 0 && strcmp(n->raw.text, "fast") != 0 &&
		    strcmp(n->raw.text, "adaptive") != 0)
			error_at(p, t->line, t->col, E0048, "#maphash takes adaptive (the default: fast until a probe runs long, "
			         "then keyed SipHash-1-3), sip or fast, not '%s'", n->raw.text);
	} else if (strcmp(n->raw.name, "signals") == 0) {
		if (strcmp(n->raw.text, "cancel") != 0 && strcmp(n->raw.text, "default") != 0)
			error_at(p, t->line, t->col, E0049, "#signals takes cancel (the default: SIGINT and SIGTERM cancel the "
			         "taskgroups) or default (the system's action), not '%s'", n->raw.text);
	} else { /* taskstack */
		const char *v = n->raw.text;
		unsigned long long size = 0;
		char buf[24];

		while (*v >= '0' && *v <= '9' && size <= (1ULL << 40))
			size = size * 10 + (unsigned long long)(*v++ - '0');
		if (*v == 'K' || *v == 'M' || *v == 'G') {
			size <<= *v == 'K' ? 10 : *v == 'M' ? 20 : 30;
			v++;
		}
		if (v == n->raw.text || *v || size < (64ULL << 10) || size > (1ULL << 30))
			error_at(p, t->line, t->col, E0050, "#taskstack takes a size from 64K to 1G (bytes, or a number and K, M or G), not '%s'", n->raw.text);
		snprintf(buf, sizeof buf, "%llu", size);
		n->raw.text = arena_strndup(p->a, buf, strlen(buf));
	}
	while (s < end && (*s == ' ' || *s == '\t' || *s == '\r'))
		s++;
	if (s < end && !(s + 1 < end && s[0] == '/' && s[1] == '/'))
		error_at(p, t->line, t->col, E0051, "unexpected text '%.*s' after the value of #%s", (int)(end - s), s, n->raw.name);
	return n;
}

/* const C.NAME type: a C constant or macro, usable as the value C.NAME. */
static struct node *parse_cconst(struct parser *p)
{
	struct token t = expect(p, K_CONST), name;
	struct node *n;

	if (!is_c(&p->tok)) { /* const NAME [type] = expr */
		struct token cn = expect(p, T_IDENT);

		n = mk(p, N_CONST, &t);
		n->cst.name = text(p, &cn);
		if (p->tok.kind != T_ASSIGN)
			n->cst.type = parse_type(p);
		expect(p, T_ASSIGN);
		n->cst.value = parse_expr(p);
		return n;
	}
	advance(p);
	expect(p, T_DOT);
	name = expect(p, T_IDENT);
	n = mk(p, N_CCONST, &t);
	n->param.name = text(p, &name);
	n->param.type = parse_type(p);
	return n;
}

/* fn name(params) [type] block | fn C.name(params [, ...]) [type] [block]
 * fn (r T) name(...): a method; the receiver is not a parameter. */
static struct node *parse_fn(struct parser *p)
{
	struct token t = expect(p, K_FN);
	struct token name;
	struct node *n, *recv = NULL;
	int is_cfn;

	if (accept(p, T_LPAREN)) {
		int is_keep = keep_ahead(p, 1) ? (advance(p), 1) : 0; /* fn (keep r &T): kept or returned */
		int is_into = into_ahead(p, 1) ? (advance(p), 1) : 0; /* fn (into r &T): stored in */
		int is_mut = is_into || accept(p, K_MUT); /* fn (mut r &T): a receiver written through */
		struct token rt = expect(p, T_IDENT);

		recv = mk(p, N_PARAM, &rt);
		recv->param.is_mut = is_mut;
		recv->param.is_into = is_into;
		recv->param.is_keep = is_keep;
		recv->param.name = text(p, &rt);
		recv->param.type = parse_type(p);
		expect(p, T_RPAREN);
		if (is_c(&p->tok))
			error_at(p, p->tok.line, p->tok.col, E0052, "a method can't be a C function");
	}
	is_cfn = is_c(&p->tok);
	if (is_cfn) {
		advance(p);
		expect(p, T_DOT);
	}
	name = expect(p, T_IDENT);
	n = mk(p, is_cfn ? N_CFN : N_FN, &t);
	n->fn.name = text(p, &name);
	n->fn.nline = name.line | p->fbits;
	n->fn.ncol = name.col;
	n->fn.recv = recv;
	if (p->tok.kind == T_LBRACK) {
		if (recv)
			error_at(p, p->tok.line, p->tok.col, E0053, "method %s has no type parameters of its own; "
			         "it uses its struct's: fn (s &Stack[T]) name(...)", n->fn.name);
		if (is_cfn)
			error_at(p, p->tok.line, p->tok.col, E0054, "C function %s can't have type parameters", n->fn.name);
		n->fn.tparams = parse_tparams(p);
	}
	{
		const struct node *tp;

		for (tp = n->fn.tparams; tp; tp = tp->next) /* for literals' errors */
			declared(p, tp->param.name);
	}
	parse_fn_rest(p, n, is_cfn, &t);
	if (recv)
		declared(p, recv->param.name);
	return n;
}

/* (params) R { body } of function n, which starts at t */
static void parse_fn_rest(struct parser *p, struct node *n, int is_cfn, const struct token *t)
{
	struct node **tail;

	expect(p, T_LPAREN);
	tail = &n->fn.params;
	while (p->tok.kind != T_RPAREN) {
		struct token pt = p->tok;
		struct node *param;

		if (accept(p, T_ELLIPSIS)) {
			if (!is_cfn)
				error_at(p, pt.line, pt.col, E0055, "variadic parameters are only allowed in C declarations");
			n->fn.variadic = 1;
			break;
		}
		{
			int is_keep = keep_ahead(p, 1) ? (advance(p), 1) : 0; /* keep name T: kept or returned */
			int is_into = into_ahead(p, 1) ? (advance(p), 1) : 0; /* into name T: stored in */
			int is_mut = is_into || accept(p, K_MUT); /* mut name T: a parameter the body may change */

			pt = expect(p, T_IDENT);
			param = mk(p, N_PARAM, &pt);
			param->param.is_mut = is_mut;
			param->param.is_into = is_into;
			param->param.is_keep = is_keep;
		}
		param->param.name = text(p, &pt);
		param->param.type = parse_type(p);
		declared(p, param->param.name);
		*tail = param;
		tail = &param->next;
		if (!accept(p, T_COMMA))
			break;
	}
	expect(p, T_RPAREN);
	if (starts_type(p->tok.kind))
		n->fn.ret = parse_type(p);
	if (!is_cfn || p->tok.kind == T_LBRACE) { /* fn C.name(...) { }: a C function written in G */
		if (n->fn.variadic)
			error_at(p, t->line, t->col, E0056, "C function %s, defined in G, can't be variadic", n->fn.name);
		n->fn.body = parse_block(p);
	}
}

/* interface Name { fn m(params) R ... }: the methods a type fits it with */
static struct node *parse_interface(struct parser *p)
{
	struct token t = expect(p, K_INTERFACE), name = expect(p, T_IDENT);
	struct node *n = mk(p, N_IFACE, &t), **tail = &n->enum_.variants;

	n->enum_.name = text(p, &name);
	expect(p, T_LBRACE);
	for (;;) {
		struct token ft, mn;
		struct node *m;

		while (accept(p, T_SEMI)) {
		}
		if (p->tok.kind == T_RBRACE)
			break;
		{
			int nowait = nowait_ahead(p, K_FN); /* nowait fn m(): every implementation promises it */

			if (nowait)
				advance(p);
			ft = expect(p, K_FN);
			m = mk(p, N_FN, &ft);
			m->fn.nowait = nowait;
		}
		m->fn.marks = 1;
		if (accept(p, T_LPAREN)) { /* fn (mut) m(): it may write its receiver; fn (into) m(): store in it */
			int into = into_ahead(p, -1);

			if (into)
				advance(p);
			else
				expect(p, K_MUT);
			expect(p, T_RPAREN);
			m->fn.wctx = into ? 2 : 1;
		}
		mn = expect(p, T_IDENT);
		m->fn.name = text(p, &mn);
		parse_fn_rest(p, m, 1, &ft); /* as a C declaration: no body */
		if (m->fn.variadic)
			error_at(p, ft.line, ft.col, E0057, "interface method %s can't be variadic", m->fn.name);
		if (p->tok.kind == T_LBRACE)
			error_at(p, p->tok.line, p->tok.col, E0058, "interface method %s has no body: the types that fit the interface give it one", m->fn.name);
		*tail = m;
		tail = &m->next;
		if (p->tok.kind != T_SEMI && p->tok.kind != T_RBRACE)
			unexpected(p, "newline or ';' after an interface's method");
	}
	expect(p, T_RBRACE);
	if (!n->enum_.variants)
		error_at(p, t.line, t.col, E0059, "interface %s needs at least one method", n->enum_.name);
	return n;
}

/* One top-level declaration (the current token starts it). */
/* test "name" { body }: a function returning !, with no name to call it by */
static struct node *parse_test(struct parser *p)
{
	struct token t = p->tok, s;
	struct node *n;

	advance(p);
	s = expect(p, T_STRING);
	if (s.start[0] != '"')
		error_at(p, s.line, s.col, E0060, "a test's name is a \"...\" string");
	n = mk(p, N_FN, &t);
	n->fn.name = arena_strndup(p->a, t.start, (size_t)(s.start + s.len - t.start)); /* test "name" */
	n->fn.ret = mk(p, N_TRES, &t);
	n->fn.test = ++p->tests;
	n->fn.body = parse_block(p);
	return n;
}

static int is_test(const struct token *t)
{
	return t->kind == T_IDENT && t->len == 4 && memcmp(t->start, "test", 4) == 0;
}

static void parse_quals(struct parser *p, int *q, struct token *qt)
{
	while (is_qual(&p->tok)) {
		int k = qual_of(&p->tok);

		if (q[k]) {
			if (k == QU_NOWAIT)
				error_at(p, p->tok.line, p->tok.col, E0061, "nowait twice");
			else if (k == QU_NOALLOC)
				error_at(p, p->tok.line, p->tok.col, E0062, "noalloc twice");
			else if (k == QU_BLOCKS)
				error_at(p, p->tok.line, p->tok.col, E0080, "blocks twice");
			else
				error_at(p, p->tok.line, p->tok.col, E0081, "waits twice");
		}
		q[k] = 1;
		qt[k] = p->tok;
		advance(p);
	}
}

static struct node *parse_decl(struct parser *p)
{
	struct token t = p->tok, pt = p->tok, qt[QU_N];
	struct node *n;
	int pub = 0, q[QU_N] = { 0, 0, 0, 0 };

	qt[0] = qt[1] = qt[2] = qt[3] = p->tok;

	if (t.kind == K_PUB) { /* pub fn / struct / enum / const: visible to importers */
		advance(p);
		pub = 1;
		t = p->tok;
		if (quals_ahead(p))
			parse_quals(p, q, qt), t = p->tok; /* pub nowait fn */
		if (t.kind != K_FN && t.kind != K_STRUCT && t.kind != K_ENUM && t.kind != K_CONST && t.kind != K_TYPE &&
		    t.kind != K_INTERFACE)
			error_at(p, pt.line, pt.col, E0063, "pub goes before fn, struct, enum, interface or const");
	}

	if (!pub && quals_ahead(p)) { /* nowait fn, noalloc fn */
		parse_quals(p, q, qt);
		t = p->tok;
	}
	if (t.kind == T_INCLUDE || t.kind == T_CBLOCK) {
		advance(p);
		n = mk(p, t.kind == T_INCLUDE ? N_INCLUDE : N_CBLOCK, &t);
		n->raw.text = text(p, &t);
	} else if (t.kind == T_LINK) {
		advance(p);
		n = parse_link(p, &t);
	} else if (t.kind == T_SETTING) {
		advance(p);
		n = parse_setting(p, &t);
	} else if (t.kind == K_IMPORT) {
		struct token f;
		const char *alias = NULL;

		advance(p);
		if (p->tok.kind == T_IDENT) { /* import name "path" */
			alias = text(p, &p->tok);
			advance(p);
		}
		f = expect(p, T_STRING);
		n = mk(p, N_IMPORT, &t);
		n->raw.name = alias;
		n->raw.text = arena_strndup(p->a, f.start + 1, f.len - 2);
		if (f.len < 3 || memchr(n->raw.text, '\\', f.len - 2) || memchr(n->raw.text, '$', f.len - 2))
			error_at(p, f.line, f.col, E0068, "import needs a plain file path: import \"other.gx\"");
	} else if (t.kind == K_CONST) {
		n = parse_cconst(p);
	} else if (t.kind == K_STRUCT || t.kind == K_TYPE) {
		n = parse_struct(p);
	} else if (t.kind == K_ENUM) {
		n = parse_enum(p);
	} else if (t.kind == K_INTERFACE) {
		n = parse_interface(p);
	} else if (t.kind == K_FN) {
		n = parse_fn(p);
	} else if (is_test(&t) && !pub) {
		n = parse_test(p);
	} else {
		unexpected(p, "declaration (fn, struct, enum, interface, const, test, import, #include, #link or C block)");
	}
	if (pub && (n->kind == N_CFN || n->kind == N_CCONST || n->kind == N_CTYPE || (n->kind == N_STRUCT && n->struct_.c)))
		error_at(p, pt.line, pt.col, E0069, "C declarations are visible to importers already: drop pub");
	if (q[QU_NOWAIT] && !(q[QU_BLOCKS] || q[QU_WAITS])) {
		if (n->kind != N_FN || !n->fn.body)
			error_at(p, qt[QU_NOWAIT].line, qt[QU_NOWAIT].col,
			         E0075, "nowait goes before a function with a body (C never waits, unless declared waits)");
		n->fn.nowait = 1;
	}
	if (q[QU_NOALLOC] && !(q[QU_BLOCKS] || q[QU_WAITS])) {
		if (n->kind != N_FN || !n->fn.body || n->fn.test)
			error_at(p, qt[QU_NOALLOC].line, qt[QU_NOALLOC].col, E0071, "noalloc goes before a function with a body");
		n->fn.noalloc = 1;
	}
	if (q[QU_BLOCKS] || q[QU_WAITS]) {
		int k = q[QU_BLOCKS] ? QU_BLOCKS : QU_WAITS;

		if (n->kind != N_CFN || n->fn.body)
			error_at(p, qt[k].line, qt[k].col, k == QU_WAITS ? E0076 : E0077, k == QU_WAITS ?
			         "waits declares C (a fn C. that calls the scheduler); a G function's waits are inferred (gxc -w)" :
			         "blocks declares C (a fn C. that may block: a thread of a pool makes the call); "
			         "for G code use spawn or parallel");
		if (q[QU_BLOCKS] && q[QU_WAITS])
			error_at(p, qt[QU_WAITS].line, qt[QU_WAITS].col, E0078, "a fn C. can't be both blocks (it runs on another "
			         "thread) and waits (it calls the scheduler)");
		if (q[QU_NOWAIT] || q[QU_NOALLOC])
			error_at(p, qt[k].line, qt[k].col, E0079, "nowait and noalloc are promises about a G function's body: not on a fn C.");
		n->fn.blocking = q[QU_BLOCKS];
		n->fn.waits = q[QU_WAITS];
	}
	n->pub = pub;
	if (p->tok.kind != T_SEMI && p->tok.kind != T_END)
		unexpected(p, "newline or ';' after declaration");
	return n;
}

static int starts_decl(enum tok_kind k)
{
	return k == K_FN || k == K_STRUCT || k == K_ENUM || k == K_INTERFACE || k == K_CONST || k == K_IMPORT ||
	       k == K_TYPE || k == K_PUB ||
	       k == T_INCLUDE || k == T_LINK || k == T_SETTING || k == T_CBLOCK;
}


struct node *parse_file(struct arena *a, const char *path, const char *src)
{
	struct parser p;
	struct node *root, **volatile tail;
	jmp_buf jb, *saved = recover;

	p.a = a;
	p.path = path;
	p.allow_value = 0;
	p.no_composite = 0;
	p.depth = 0;
	p.prev_line = 0;
	p.tests = 0;
	p.lits_tail = NULL;
	p.nnames = 0;
	p.fbits = src_add(path) << LINE_SHIFT;
	if (strstr(src, "Copyright (C) 1993 by Sun Microsystems")) /* (a copy of the library too) */
		src_msun = 1;
	if (strstr(src, "Copyright © WHATWG"))
		src_whatwg = 1;
	memset(&p.tok, 0, sizeof p.tok);
	p.tok.kind = T_SEMI;
	lex_init(&p.lx, path, src);
	advance(&p);
	root = node_new(a, N_ROOT, 1, 1);
	tail = &root->root.items;
	for (;;) {
		struct node *n;

		while (accept(&p, T_SEMI)) {
		}
		if (p.tok.kind == T_END)
			break;
		recover = &jb;
		p.lits = NULL;
		p.lits_tail = &p.lits;
		p.nnames = 0;
		if (setjmp(jb) == 0) {
			n = parse_decl(&p);
			*tail = n;
			tail = &n->next;
			for (n = p.lits; n; n = n->next) { /* its function literals, lifted */
				*tail = n;
				tail = &n->next;
			}
		} else { /* skip to the next declaration at the top level */
			p.allow_value = 0;
			p.no_composite = 0;
			nest = 0;
			do
				advance(&p);
			while (p.tok.kind != T_END &&
			       !(starts_decl(p.tok.kind) && p.tok.line > p.prev_line && (p.depth == 0 || p.tok.col == 1)));
			p.depth = 0;
		}
	}
	recover = saved;
	{ /* every function is under the marks (a C function's G body too) */
		struct node *n;

		for (n = root->root.items; n; n = n->next)
			if (n->kind == N_FN || (n->kind == N_CFN && n->fn.body))
				n->fn.marks = 1;
	}
	return root;
}
