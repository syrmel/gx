#include <stdlib.h>
#include <string.h>
#include "fmt.h"
#include "lex.h"
#include "util.h"

/* gxc -f: the canonical layout of a source file, from its tokens.
 *
 * Lines stay as written (never joined or split); each is re-indented with
 * tabs by bracket nesting (brackets opened on one line indent the following
 * lines once), plus one level for a line continuing an expression (the line
 * before ended in an operator). A line that starts by closing brackets
 * counts only those that stay open through it (so `}, o))`, ending a
 * function literal inside a call, lines up with the call, as in Go). Within a line, spacing is normalized where
 * the grammar decides it; where only context could (xs []int vs xs[0],
 * Point{ vs if x {, x &T vs a & b), the source's choice of space or none is
 * kept. Comments, strings and C blocks are copied verbatim; runs of blank
 * lines become one, and blank lines just inside braces go. The result parses
 * to the same program (make test checks every .gx file in the tree). */

struct ftok {
	enum tok_kind k;
	const char *s;
	size_t len;
	int line, end; /* first and last line */
	int sp;        /* whitespace before it in the source */
	int sp_after;  /* whitespace after it */
	int prefix;    /* a prefix operator here (-x, &T, ?T, !T), not a binary or postfix one */
};

static int is_ender(enum tok_kind k)
{
	switch (k) {
	case T_IDENT: case T_INT: case T_FLOAT: case T_STRING: case T_CHAR:
	case T_RPAREN: case T_RBRACK: case T_RBRACE: case K_TRUE: case K_FALSE: case K_NONE:
	case T_INC: case T_DEC:
		return 1;
	default:
		return 0;
	}
}

/* t ends an operand: a name, literal, closer, x++ or postfix f()? */
static int ends(const struct ftok *t)
{
	return is_ender(t->k) || (t->k == T_QUESTION && !t->prefix);
}

static int is_binary_op(enum tok_kind k)
{
	switch (k) {
	case T_PLUS: case T_MINUS: case T_STAR: case T_SLASH: case T_PERCENT:
	case T_EQ: case T_NE: case T_LT: case T_LE: case T_GT: case T_GE:
	case T_ANDAND: case T_OROR: case T_AMP: case T_PIPE: case T_CARET: case T_SHL: case T_SHR:
	case T_ASSIGN: case T_DECLARE: case T_ADD_ASSIGN: case T_SUB_ASSIGN: case T_MUL_ASSIGN:
	case T_DIV_ASSIGN: case T_MOD_ASSIGN: case T_AND_ASSIGN: case T_OR_ASSIGN: case T_XOR_ASSIGN:
	case T_SHL_ASSIGN: case T_SHR_ASSIGN:
	case T_ADDW: case T_SUBW: case T_MULW: case T_ADDW_ASSIGN: case T_SUBW_ASSIGN: case T_MULW_ASSIGN:
		return 1;
	default:
		return 0;
	}
}

static int is_keyword(enum tok_kind k) { return k >= K_BREAK && k < T__COUNT; }
static int is_opener(enum tok_kind k) { return k == T_LPAREN || k == T_LBRACK || k == T_LBRACE; }
static int is_closer(enum tok_kind k) { return k == T_RPAREN || k == T_RBRACK || k == T_RBRACE; }

/* Is t, after prev (NULL at a line start) and before next (NULL at the
 * end), a prefix operator? */
static int prefix_role(const struct ftok *prev, const struct ftok *t, const struct ftok *next,
                       const struct ftok *end)
{
	const struct ftok *q;

	switch (t->k) {
	case T_NOT: case T_TILDE:
		return 1;
	case T_MINUS: case T_SUBW: case T_STAR: case T_AMP: case T_ANDAND: case T_QUESTION:
		break;
	default:
		return 0;
	}
	if (!prev || prev->prefix || !ends(prev))
		return 1;
	if (t->k == T_AMP || t->k == T_ANDAND) /* x &T, []&T: a type; a & b: an operator */
		return !t->sp_after;
	if (t->k == T_QUESTION) { /* x ?int, x ??int: a type; f()?, f()??: propagation */
		/* what follows the run of ?s decides for all of them */
		for (q = t; !q->sp_after && next && next->k == T_QUESTION; next = next + 1 < end ? next + 1 : NULL)
			q = next;
		return !q->sp_after && next && next->line == t->line &&
		       (next->k == T_IDENT || next->k == T_AMP || next->k == T_ANDAND || next->k == T_LBRACK ||
		        next->k == K_MAP || next->k == K_CHAN || next->k == K_FN ||
		        (next->k == T_STAR && t->sp)); /* x ?*T, not m[k]?*2 */
	}
	return 0;
}

/* Spaces between a and b on one line (0 or 1). */
static int space(const struct ftok *a, const struct ftok *b)
{
	enum tok_kind x = a->k, y = b->k;

	if (y == T_COMMENT || x == T_COMMENT)
		return 1;
	if (y == T_COMMA || y == T_SEMI || y == T_RPAREN || y == T_RBRACK || y == T_COLON)
		return 0;
	if (x == T_LPAREN || x == T_LBRACK || x == T_DOT || y == T_DOT || x == T_DOTDOT || y == T_DOTDOT ||
	    x == T_ELLIPSIS)
		return 0;
	if (x == T_COMMA || x == T_SEMI || x == T_COLON)
		return 1;
	if ((y == T_INC || y == T_DEC) && ends(a))
		return 0;
	if (b->prefix) /* -x, &T: after an operand only where the source spaced it (x &T vs []&T) */
		return ends(a) || x == T_LBRACE ? b->sp : !a->prefix;
	if (a->prefix)
		return y == T_LBRACE; /* bare ! (result type) before a body */
	if (y == T_QUESTION) /* postfix ? */
		return 0;
	if (is_binary_op(x) || is_binary_op(y) || x == K_OR || y == K_OR)
		return 1;
	if (y == T_LPAREN) {
		if (x == K_FN || x == T_LBRACE)
			return b->sp; /* fn(T) R, a type; fn (r T) m(), a method; { (a | b) } */
		if (x == K_GROUP)
			return 0; /* taskgroup(timeout, grace), as a call */
		return is_keyword(x) && x != K_NONE && x != K_TRUE && x != K_FALSE;
	}
	if (y == T_LBRACK) {
		if (x == K_MAP || x == K_CHAN || x == T_RBRACK || x == T_STRING)
			return 0;
		if (x == T_IDENT || x == T_RPAREN)
			return b->sp; /* xs []int vs xs[0]; f() []int vs f()[0] */
		return 1;
	}
	if (x == T_RBRACK && (y == T_IDENT || y == K_MAP || y == K_CHAN || y == K_FN || y == K_CONST))
		return 0; /* []int, map[K]V, []fn(int), []chan[T], []const &T */
	if (y == T_LBRACE) {
		if (x == T_IDENT || x == T_RBRACK)
			return b->sp; /* Point{...}, []int{...} vs if x {, for x in xs { */
		return 1;
	}
	if (x == T_LBRACE)
		return y == T_RBRACE ? 0 : b->sp; /* {}, S{x: 1} vs { return 1 } */
	if (y == T_RBRACE)
		return b->sp;
	return 1;
}

/* the line ends in the middle of an expression: indent the next one */
static int continues(enum tok_kind k)
{
	return is_binary_op(k) || k == K_OR || k == T_DOT;
}


/* Output goes to a buffer first, line by line, so trailing comments on
 * consecutive lines can be aligned (gofmt's rule): a run of lines with the
 * same indentation, each ending in a comment after code, puts the comments
 * one space past the longest code. */
struct obuf {
	char *s;
	size_t n, cap;
	struct oline { size_t at, comment; int tabs; } *lines; /* comment: offset in the line, 0: none */
	size_t nl, lcap;
};

static void ob_put(struct obuf *b, const char *s, size_t n)
{
	if (b->n + n + 1 > b->cap) {
		while (b->n + n + 1 > b->cap)
			b->cap = b->cap ? b->cap * 2 : 65536;
		b->s = realloc(b->s, b->cap);
		if (!b->s)
			die("out of memory");
	}
	memcpy(b->s + b->n, s, n);
	b->n += n;
}

static void ob_line(struct obuf *b, int tabs)
{
	if (b->nl == b->lcap) {
		b->lcap = b->lcap ? b->lcap * 2 : 1024;
		b->lines = realloc(b->lines, b->lcap * sizeof *b->lines);
		if (!b->lines)
			die("out of memory");
	}
	b->lines[b->nl].at = b->n;
	b->lines[b->nl].comment = 0;
	b->lines[b->nl].tabs = tabs;
	b->nl++;
}

/* display width of s[0..n): UTF-8 continuation bytes don't count */
static size_t width(const char *s, size_t n)
{
	size_t w = 0, i;

	for (i = 0; i < n; i++)
		if (((unsigned char)s[i] & 0xc0) != 0x80)
			w++;
	return w;
}

static void ob_write(FILE *o, const struct obuf *b)
{
	size_t i, j, k;

	for (i = 0; i < b->nl; i = j) {
		size_t col = 0;

		/* the run of lines from i aligned together */
		for (j = i; j < b->nl && b->lines[j].comment && b->lines[j].tabs == b->lines[i].tabs; j++) {
			size_t w = width(b->s + b->lines[j].at, b->lines[j].comment - 1);

			if (w > col)
				col = w;
		}
		if (j == i) { /* not a commented line: as it is */
			size_t end = i + 1 < b->nl ? b->lines[i + 1].at : b->n;

			fwrite(b->s + b->lines[i].at, 1, end - b->lines[i].at, o);
			j = i + 1;
			continue;
		}
		for (k = i; k < j; k++) {
			const struct oline *l = &b->lines[k];
			size_t end = k + 1 < b->nl ? b->lines[k + 1].at : b->n;
			size_t w = width(b->s + l->at, l->comment - 1);

			fwrite(b->s + l->at, 1, l->comment - 1, o);
			while (w++ < col)
				fputc(' ', o);
			fputc(' ', o);
			fwrite(b->s + l->at + l->comment, 1, end - l->at - l->comment, o);
		}
	}
}

static void put_trimmed(struct obuf *b, const char *s, size_t n)
{
	while (n && (s[n - 1] == ' ' || s[n - 1] == '\t' || s[n - 1] == '\r'))
		n--;
	ob_put(b, s, n);
}

void fmt_file(FILE *o, const char *path, const char *src)
{
	struct obuf ob = { NULL, 0, 0, NULL, 0, 0 };
	struct lexer lx;
	struct ftok *t = NULL;
	size_t n = 0, cap = 0, i, j;
	struct open { enum tok_kind k; int line; } *stack;
	size_t depth = 0;
	const struct ftok *last = NULL; /* the last token written, comments aside */

	lex_init(&lx, path, src);
	lx.comments = 1;
	for (;;) {
		struct token k = lex_next(&lx);
		const char *p;

		if (k.kind == T_END)
			break;
		if (k.kind == T_SEMI && k.len == 0)
			continue; /* inserted at a newline */
		if (n == cap) {
			cap = cap ? cap * 2 : 1024;
			t = realloc(t, cap * sizeof *t);
			if (!t)
				die("out of memory");
		}
		t[n].k = k.kind;
		t[n].s = k.start;
		t[n].len = k.len;
		t[n].line = t[n].end = k.line;
		for (p = k.start; p < k.start + k.len; p++)
			if (*p == '\n')
				t[n].end++;
		t[n].sp = k.start > src && (k.start[-1] == ' ' || k.start[-1] == '\t');
		t[n].sp_after = k.kind != T_CBLOCK && (k.start[k.len] == ' ' || k.start[k.len] == '\t');
		t[n].prefix = 0;
		n++;
	}
	stack = malloc((n + 1) * sizeof *stack);
	if (!stack)
		die("out of memory");
	for (i = 0; i < n; i++) {
		struct ftok *c = &t[i];
		int newline = i == 0 || c->line > t[i - 1].end;

		c->prefix = prefix_role(newline ? NULL : &t[i - 1], c, i + 1 < n ? &t[i + 1] : NULL, t + n);
		if (newline) {
			size_t closers = 0, keep, groups = 0;
			int indent;

			if (i > 0) {
				int blank = c->line - t[i - 1].end > 1;

				if (blank && t[i - 1].k != T_LBRACE && c->k != T_RBRACE)
					ob_put(&ob, "\n", 1), ob_line(&ob, 0);
				ob_put(&ob, "\n", 1);
			}
			for (j = i; j < n && t[j].line == c->line && is_closer(t[j].k); j++)
				closers++;
			keep = closers < depth ? depth - closers : 0;
			if (closers) { /* the brackets open at its start that it doesn't close */
				size_t d = depth;

				for (j = i; j < n && t[j].line == c->line; j++)
					if (is_opener(t[j].k))
						d++;
					else if (is_closer(t[j].k) && d && --d < keep)
						keep = d;
			}
			for (j = 0; j < keep; j++)
				if (j == 0 || stack[j].line != stack[j - 1].line)
					groups++;
			indent = (int)groups;
			if (last && continues(last->k) && !is_closer(c->k))
				indent++;
			ob_line(&ob, indent);
			while (indent-- > 0)
				ob_put(&ob, "\t", 1);
		} else if (space(&t[i - 1], c)) {
			ob_put(&ob, " ", 1);
		}
		if (c->k == T_COMMENT && !newline && c->line == c->end && (i + 1 == n || t[i + 1].line > c->line))
			ob.lines[ob.nl - 1].comment = ob.n - ob.lines[ob.nl - 1].at; /* after code: aligned */
		if (c->k == T_CBLOCK) { /* the token is what's between the braces */
			ob_put(&ob, "C {", 3);
			ob_put(&ob, c->s, c->len);
			ob_put(&ob, "}", 1);
		} else if (c->k == T_COMMENT || c->k == T_INCLUDE || c->k == T_LINK || c->k == T_SETTING) {
			put_trimmed(&ob, c->s, c->len);
		} else {
			ob_put(&ob, c->s, c->len);
		}
		if (is_opener(c->k)) {
			stack[depth].k = c->k;
			stack[depth].line = c->line;
			depth++;
		} else if (is_closer(c->k) && depth) {
			depth--;
		}
		if (c->k != T_COMMENT)
			last = c;
	}
	if (n)
		ob_put(&ob, "\n", 1);
	ob_write(o, &ob);
	free(ob.s);
	free(ob.lines);
	free(stack);
	free(t);
}
