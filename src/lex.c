#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include "diag.h"
#include "lex.h"
#include "util.h"

static const char *const names[] = {
#define X(n, s) #n,
	TOKENS(X)
#undef X
#define X(n, s) "KW_" #n,
	KEYWORDS(X)
#undef X
};
/* Fails to compile if the name table and enum drift apart. */
_Static_assert(sizeof names / sizeof names[0] == T__COUNT, "token name table out of sync with enum");

static const struct { const char *s; enum tok_kind k; } keywords[] = {
#define X(n, s) { s, K_##n },
	KEYWORDS(X)
#undef X
};

const char *tok_name(enum tok_kind k)
{
	return (unsigned)k < T__COUNT ? names[k] : "?";
}

static _Noreturn void lex_die(const struct lexer *lx, int line, int col, const char *code, const char *fmt, ...)
{
	char msg[512];
	va_list ap;

	va_start(ap, fmt);
	vsnprintf(msg, sizeof msg, fmt, ap);
	va_end(ap);
	die("%s:%d:%d: error: %s [%s]", lx->path, line, col, msg, code);
}

/* an integer type's name: T%( is the truncating conversion */
static int wrap_conv(const char *s, size_t n)
{
	static const char *const names[] = { "int", "i8", "i16", "i32", "i64", "u8", "u16", "u32", "u64", "usize" };
	size_t i;

	for (i = 0; i < sizeof names / sizeof names[0]; i++)
		if (strlen(names[i]) == n && strncmp(names[i], s, n) == 0)
			return 1;
	return 0;
}

static int is_ident_start(int c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_'; }
static int is_digit(int c) { return c >= '0' && c <= '9'; }
static int is_hex(int c) { return is_digit(c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'); }

static void adv(struct lexer *lx)
{
	if (*lx->p == '\n') {
		lx->line++;
		lx->col = 1;
	} else {
		lx->col++;
	}
	lx->p++;
}

/* Go's rule: a newline ends the statement if the line's last token could end one. */
static int needs_semi(enum tok_kind k)
{
	switch (k) {
	case T_IDENT: case T_INT: case T_FLOAT: case T_STRING: case T_CHAR:
	case T_INCLUDE: case T_LINK: case T_SETTING: case T_CBLOCK:
	case T_RPAREN: case T_RBRACK: case T_RBRACE: case T_INC: case T_DEC:
	case K_RETURN: case K_BREAK: case K_CONTINUE: case K_TRUE: case K_FALSE:
	case K_NONE: case T_QUESTION: case T_NOT: /* a result !, which may end a type */
		return 1;
	default:
		return 0;
	}
}

void lex_init(struct lexer *lx, const char *path, const char *src)
{
	lx->path = path;
	lx->p = src;
	lx->line = 1;
	lx->col = 1;
	lx->last = T_SEMI;
	lx->comments = 0;
}

static struct token emit_at(struct lexer *lx, enum tok_kind k, const char *s,
                            size_t len, int line, int col)
{
	struct token t;

	t.kind = k;
	t.start = s;
	t.len = len;
	t.line = line;
	t.col = col;
	lx->last = k;
	return t;
}

/* Returns 1 if the comment spans a newline (which then counts as one). */
static int skip_block_comment(struct lexer *lx)
{
	int line = lx->line, col = lx->col, nl = 0;

	adv(lx);
	adv(lx);
	for (;;) {
		if (*lx->p == '\0')
			lex_die(lx, line, col, E0001, "unterminated comment");
		if (lx->p[0] == '*' && lx->p[1] == '/') {
			adv(lx);
			adv(lx);
			return nl;
		}
		if (*lx->p == '\n')
			nl = 1;
		adv(lx);
	}
}

/* what the lexer found, for a message: 'c', or the end of the line or file */
static const char *show(char *buf, size_t n, unsigned char c)
{
	if (c == '\0')
		return "the end of the file";
	if (c == '\n')
		return "the end of the line";
	if (c >= 0x20 && c < 0x7f)
		snprintf(buf, n, "'%c'", c);
	else
		snprintf(buf, n, "byte 0x%02x", c);
	return buf;
}

static void scan_escape(struct lexer *lx)
{
	int line = lx->line, col = lx->col;

	adv(lx); /* backslash */
	switch (*lx->p) {
	case 'n': case 't': case 'r': case '0':
	case '\\': case '\'': case '"': case '$':
		adv(lx);
		return;
	case 'x':
		adv(lx);
		if (!is_hex(lx->p[0]) || !is_hex(lx->p[1]))
			lex_die(lx, line, col, E0002, "\\x needs two hex digits");
		adv(lx);
		adv(lx);
		return;
	default: {
		char b[16];

		lex_die(lx, line, col, E0003, "unknown escape sequence: '\\' followed by %s", show(b, sizeof b, (unsigned char)*lx->p));
	}
	}
}

/* strings inside ${ } inside strings: each level is a C call (the parser has
 * its own limit, MAX_NEST, for what it builds) */
enum { MAX_STRING_NEST = 100, MAX_NAME = 255 };

static void scan_char(struct lexer *lx, int line, int col);
static void scan_string(struct lexer *lx, int line, int col, int nest);

/* At "${" inside a string: skip to the matching '}', stepping over nested
 * string and char literals (which may themselves interpolate). */
static void scan_interp(struct lexer *lx, int nest)
{
	int line = lx->line, col = lx->col, depth = 1;

	if (nest > MAX_STRING_NEST)
		lex_die(lx, line, col, E0085, "strings nested in ${ } more than 100 deep");
	adv(lx);
	adv(lx);
	for (;;) {
		switch (*lx->p) {
		case '\0':
		case '\n':
			lex_die(lx, line, col, E0004, "unterminated ${ in string");
		case '"':
			scan_string(lx, lx->line, lx->col, nest + 1);
			break;
		case '\'':
			scan_char(lx, lx->line, lx->col);
			break;
		case '{':
			depth++;
			adv(lx);
			break;
		case '}':
			adv(lx);
			if (--depth == 0)
				return;
			break;
		default:
			adv(lx);
		}
	}
}

static void scan_string(struct lexer *lx, int line, int col, int nest)
{
	adv(lx); /* opening quote */
	for (;;) {
		switch (*lx->p) {
		case '"':
			adv(lx);
			return;
		case '\\':
			scan_escape(lx);
			break;
		case '$':
			if (lx->p[1] == '{')
				scan_interp(lx, nest);
			else
				adv(lx);
			break;
		case '\0':
		case '\n':
			lex_die(lx, line, col, E0005, "unterminated string");
		default:
			adv(lx);
		}
	}
}

/* `raw`: any bytes but a backtick, across lines; no escapes, no interpolation */
static void scan_raw(struct lexer *lx, int line, int col)
{
	adv(lx);
	while (*lx->p != '`') {
		if (*lx->p == '\0')
			lex_die(lx, line, col, E0006, "unterminated raw string (` ... `)");
		adv(lx);
	}
	adv(lx);
}

static void scan_char(struct lexer *lx, int line, int col)
{
	adv(lx);
	if (*lx->p == '\\')
		scan_escape(lx);
	else if (*lx->p == '\'' || *lx->p == '\n' || *lx->p == '\0')
		lex_die(lx, line, col, E0007, "empty or unterminated char literal");
	else
		adv(lx);
	if (*lx->p != '\'') {
		char b[16];

		lex_die(lx, line, col, E0008, "char literal must be exactly one byte: found %s where ' should close it", show(b, sizeof b, (unsigned char)*lx->p));
	}
	adv(lx);
}

static enum tok_kind scan_number(struct lexer *lx, int line, int col)
{
	enum tok_kind k = T_INT;

	if (lx->p[0] == '0' && (lx->p[1] == 'x' || lx->p[1] == 'X')) {
		adv(lx);
		adv(lx);
		if (!is_hex(*lx->p))
			lex_die(lx, line, col, E0009, "hex literal needs digits after 0%c", lx->p[-1]);
		while (is_hex(*lx->p))
			adv(lx);
	} else if (lx->p[0] == '0' && (lx->p[1] == 'o' || lx->p[1] == 'O')) {
		adv(lx);
		adv(lx);
		if (*lx->p < '0' || *lx->p > '7')
			lex_die(lx, line, col, E0010, "octal literal needs digits (0-7) after 0%c", lx->p[-1]);
		while (*lx->p >= '0' && *lx->p <= '7')
			adv(lx);
	} else if (lx->p[0] == '0' && (lx->p[1] == 'b' || lx->p[1] == 'B')) {
		adv(lx);
		adv(lx);
		if (*lx->p != '0' && *lx->p != '1')
			lex_die(lx, line, col, E0011, "binary literal needs digits (0 or 1) after 0%c", lx->p[-1]);
		while (*lx->p == '0' || *lx->p == '1')
			adv(lx);
	} else {
		if (lx->p[0] == '0' && is_digit(lx->p[1]))
			lex_die(lx, line, col, E0012, "leading zeros not allowed (C would read this as octal; write 0o for octal)");
		while (is_digit(*lx->p))
			adv(lx);
		if (lx->p[0] == '.' && is_digit(lx->p[1])) {
			k = T_FLOAT;
			adv(lx);
			while (is_digit(*lx->p))
				adv(lx);
		}
		if (*lx->p == 'e' || *lx->p == 'E') {
			const char *q = lx->p + 1;

			if (*q == '+' || *q == '-')
				q++;
			if (!is_digit(*q))
				lex_die(lx, line, col, E0013, "malformed exponent: no digit after '%c'", q[-1]);
			k = T_FLOAT;
			while (lx->p < q)
				adv(lx);
			while (is_digit(*lx->p))
				adv(lx);
		}
	}
	if (is_ident_start(*lx->p) || is_digit(*lx->p)) {
		char b[16];

		lex_die(lx, line, col, E0014, "invalid character %s after number", show(b, sizeof b, (unsigned char)*lx->p));
	}
	return k;
}

/* At '{' after 'C'. Captures raw C up to the matching '}', skipping C literals and comments. */
static struct token scan_cblock(struct lexer *lx, int line, int col)
{
	const char *start;
	size_t len;
	int depth = 1;

	adv(lx); /* { */
	start = lx->p;
	for (;;) {
		char c = *lx->p;

		if (c == '\0')
			lex_die(lx, line, col, E0015, "unterminated C block");
		if (c == '"' || c == '\'') {
			adv(lx);
			while (*lx->p != c) {
				if (*lx->p == '\0' || *lx->p == '\n')
					lex_die(lx, line, col, E0016, "unterminated literal in C block");
				if (*lx->p == '\\' && lx->p[1] != '\0')
					adv(lx);
				adv(lx);
			}
			adv(lx);
		} else if (c == '/' && lx->p[1] == '/') {
			while (*lx->p != '\n' && *lx->p != '\0')
				adv(lx);
		} else if (c == '/' && lx->p[1] == '*') {
			skip_block_comment(lx);
		} else if (c == '{') {
			depth++;
			adv(lx);
		} else if (c == '}') {
			if (--depth == 0)
				break;
			adv(lx);
		} else {
			adv(lx);
		}
	}
	len = (size_t)(lx->p - start);
	adv(lx); /* } */
	return emit_at(lx, T_CBLOCK, start, len, line, col);
}

static enum tok_kind ident_kind(const char *s, size_t len)
{
	size_t i;

	for (i = 0; i < sizeof keywords / sizeof keywords[0]; i++)
		if (strlen(keywords[i].s) == len && memcmp(keywords[i].s, s, len) == 0)
			return keywords[i].k;
	return T_IDENT;
}

static enum tok_kind op(struct lexer *lx, int n, enum tok_kind k)
{
	while (n-- > 0)
		adv(lx);
	return k;
}

static enum tok_kind scan_op(struct lexer *lx, int line, int col)
{
	const char *p = lx->p;

	switch (p[0]) {
	case '(': return op(lx, 1, T_LPAREN);
	case ')': return op(lx, 1, T_RPAREN);
	case '{': return op(lx, 1, T_LBRACE);
	case '}': return op(lx, 1, T_RBRACE);
	case '[': return op(lx, 1, T_LBRACK);
	case ']': return op(lx, 1, T_RBRACK);
	case ',': return op(lx, 1, T_COMMA);
	case ';': return op(lx, 1, T_SEMI);
	case '?': return op(lx, 1, T_QUESTION);
	case '~': return op(lx, 1, T_TILDE);
	case '^': return p[1] == '=' ? op(lx, 2, T_XOR_ASSIGN) : op(lx, 1, T_CARET);
	case ':': return p[1] == '=' ? op(lx, 2, T_DECLARE) : op(lx, 1, T_COLON);
	case '=': return p[1] == '=' ? op(lx, 2, T_EQ) : op(lx, 1, T_ASSIGN);
	case '!': return p[1] == '=' ? op(lx, 2, T_NE) : op(lx, 1, T_NOT);
	case '<':
		if (p[1] == '<')
			return p[2] == '=' ? op(lx, 3, T_SHL_ASSIGN) : op(lx, 2, T_SHL);
		return p[1] == '=' ? op(lx, 2, T_LE) : op(lx, 1, T_LT);
	case '>':
		if (p[1] == '>')
			return p[2] == '=' ? op(lx, 3, T_SHR_ASSIGN) : op(lx, 2, T_SHR);
		return p[1] == '=' ? op(lx, 2, T_GE) : op(lx, 1, T_GT);
	/* +% -% *%: the wrapping operators; +%= -%= *%= */
	case '+':
		if (p[1] == '%')
			return p[2] == '=' ? op(lx, 3, T_ADDW_ASSIGN) : op(lx, 2, T_ADDW);
		return p[1] == '+' ? op(lx, 2, T_INC) : p[1] == '=' ? op(lx, 2, T_ADD_ASSIGN) : op(lx, 1, T_PLUS);
	case '-':
		if (p[1] == '%')
			return p[2] == '=' ? op(lx, 3, T_SUBW_ASSIGN) : op(lx, 2, T_SUBW);
		return p[1] == '-' ? op(lx, 2, T_DEC) : p[1] == '=' ? op(lx, 2, T_SUB_ASSIGN) : op(lx, 1, T_MINUS);
	case '*':
		if (p[1] == '%')
			return p[2] == '=' ? op(lx, 3, T_MULW_ASSIGN) : op(lx, 2, T_MULW);
		return p[1] == '=' ? op(lx, 2, T_MUL_ASSIGN) : op(lx, 1, T_STAR);
	case '/': return p[1] == '=' ? op(lx, 2, T_DIV_ASSIGN) : op(lx, 1, T_SLASH);
	case '%': return p[1] == '=' ? op(lx, 2, T_MOD_ASSIGN) : op(lx, 1, T_PERCENT);
	case '&': return p[1] == '&' ? op(lx, 2, T_ANDAND) : p[1] == '=' ? op(lx, 2, T_AND_ASSIGN) : op(lx, 1, T_AMP);
	case '|': return p[1] == '|' ? op(lx, 2, T_OROR) : p[1] == '=' ? op(lx, 2, T_OR_ASSIGN) : op(lx, 1, T_PIPE);
	case '.':
		if (p[1] == '.')
			return p[2] == '.' ? op(lx, 3, T_ELLIPSIS) : op(lx, 2, T_DOTDOT);
		return op(lx, 1, T_DOT);
	}
	if ((unsigned char)p[0] >= 0x20 && (unsigned char)p[0] < 0x7f)
		die("%s:%d:%d: error: unexpected character '%c' [" E0017 "]", lx->path, line, col, p[0]);
	die("%s:%d:%d: error: unexpected byte 0x%02x [" E0018 "]", lx->path, line, col, (unsigned char)p[0]);
	return T_END; /* not reached: tcc ignores _Noreturn in flow analysis */
}

/* #include <...> passes through to the C output; #link NAME names a library;
 * #stdout, #taskstack and #maphash set something of the program (a SETTING);
 * #waits and #blocking are refused: they are qualifiers now. */
static enum tok_kind scan_directive(struct lexer *lx, int line, int col)
{
	static const char inc[] = "#include", lnk[] = "#link", noa[] = "#noalloc", wts[] = "#waits", blk[] = "#blocking";
	static const char *const settings[] = { "#stdout", "#taskstack", "#maphash", "#signals" };
	size_t i;
	enum tok_kind k = T_END;
	char after;

	if (strncmp(lx->p, inc, sizeof inc - 1) == 0) {
		after = lx->p[sizeof inc - 1];
		if (after == ' ' || after == '\t' || after == '<' || after == '"')
			k = T_INCLUDE;
	} else if (strncmp(lx->p, lnk, sizeof lnk - 1) == 0) {
		after = lx->p[sizeof lnk - 1];
		if (after == ' ' || after == '\t')
			k = T_LINK;
	} else if (strncmp(lx->p, noa, sizeof noa - 1) == 0) {
		after = lx->p[sizeof noa - 1];
		if (after == '\n' || after == '\0' || after == ' ' || after == '\t' || after == '\r')
			lex_die(lx, line, col, E0019, "#noalloc is now a qualifier, like nowait: noalloc fn f()");
	} else if ((strncmp(lx->p, wts, sizeof wts - 1) == 0 && ((after = lx->p[sizeof wts - 1]) == '\n' || after == '\0' ||
	            after == ' ' || after == '\t' || after == '\r')) ||
	           (strncmp(lx->p, blk, sizeof blk - 1) == 0 && ((after = lx->p[sizeof blk - 1]) == '\n' || after == '\0' ||
	            after == ' ' || after == '\t' || after == '\r'))) {
		lex_die(lx, line, col, E0072, "#waits and #blocking are now qualifiers on the declaration: waits fn C.f(...), blocks fn C.f(...)");
	}
	if (k == T_END && strncmp(lx->p, "#stack", 6) == 0 && ((after = lx->p[6]) == ' ' || after == '\t'))
		lex_die(lx, line, col, E0073, "#stack is now #taskstack (it is a task's stack, not the main thread's)");
	for (i = 0; k == T_END && i < sizeof settings / sizeof settings[0]; i++)
		if (strncmp(lx->p, settings[i], strlen(settings[i])) == 0 &&
		    ((after = lx->p[strlen(settings[i])]) == ' ' || after == '\t'))
			k = T_SETTING;
	if (k == T_END)
		lex_die(lx, line, col, E0074, "only #include, #link, #stdout, #taskstack, #maphash and #signals are allowed here; put other "
		        "preprocessor lines in a C { } block");
	while (*lx->p != '\n' && *lx->p != '\0')
		adv(lx);
	return k;
}

struct token lex_next(struct lexer *lx)
{
	for (;;) {
		const char *s;
		int line, col;
		enum tok_kind kind;
		char c = *lx->p;

		if (c == '\n' || c == '\0') {
			if (needs_semi(lx->last))
				return emit_at(lx, T_SEMI, lx->p, 0, lx->line, lx->col);
			if (c == '\0')
				return emit_at(lx, T_END, lx->p, 0, lx->line, lx->col);
			adv(lx);
			continue;
		}
		if (c == ' ' || c == '\t' || c == '\r') {
			adv(lx);
			continue;
		}
		if (c == '/' && lx->p[1] == '/') {
			struct token t;

			t.start = lx->p;
			t.line = lx->line;
			t.col = lx->col;
			while (*lx->p != '\n' && *lx->p != '\0')
				adv(lx);
			if (!lx->comments)
				continue;
			t.kind = T_COMMENT;
			t.len = (size_t)(lx->p - t.start);
			return t;
		}
		if (c == '/' && lx->p[1] == '*') {
			struct token t;
			int nl;

			t.start = lx->p;
			line = lx->line;
			col = lx->col;
			nl = skip_block_comment(lx);
			if (lx->comments) { /* the formatter goes by lines, not inserted semicolons */
				t.kind = T_COMMENT;
				t.len = (size_t)(lx->p - t.start);
				t.line = line;
				t.col = col;
				return t;
			}
			if (nl && needs_semi(lx->last))
				return emit_at(lx, T_SEMI, lx->p, 0, line, col);
			continue;
		}

		s = lx->p;
		line = lx->line;
		col = lx->col;
		if (is_ident_start(c)) {
			while (is_ident_start(*lx->p) || is_digit(*lx->p))
				adv(lx);
			if (lx->p - s > MAX_NAME)
				lex_die(lx, line, col, E0086, "name is longer than 255 bytes");
			if (lx->p - s == 1 && *s == 'C') {
				const char *q = lx->p;

				while (*q == ' ' || *q == '\t')
					q++;
				if (*q == '{') {
					while (lx->p < q)
						adv(lx);
					return scan_cblock(lx, line, col);
				}
			}
			/* u8%(x): the truncating conversion, one name (an integer type's, then %) */
			if (lx->p[0] == '%' && lx->p[1] == '(' && wrap_conv(s, (size_t)(lx->p - s)))
				adv(lx);
			kind = ident_kind(s, (size_t)(lx->p - s));
		} else if (is_digit(c)) {
			kind = scan_number(lx, line, col);
		} else if (c == '"') {
			scan_string(lx, line, col, 0);
			kind = T_STRING;
		} else if (c == '`') {
			scan_raw(lx, line, col);
			kind = T_STRING; /* the parser turns it into a "..." literal */
		} else if (c == '\'') {
			scan_char(lx, line, col);
			kind = T_CHAR;
		} else if (c == '#') {
			kind = scan_directive(lx, line, col);
		} else {
			kind = scan_op(lx, line, col);
		}
		return emit_at(lx, kind, s, (size_t)(lx->p - s), line, col);
	}
}

static const char *const texts[] = {
#define X(n, s) s,
	TOKENS(X)
	KEYWORDS(X)
#undef X
};
_Static_assert(sizeof texts / sizeof texts[0] == T__COUNT, "token text table out of sync with enum");

const char *tok_text(enum tok_kind k)
{
	return (unsigned)k < T__COUNT ? texts[k] : "?";
}

/* For sub-lexers (string interpolation): positions continue from line:col. */
void lex_init_at(struct lexer *lx, const char *path, const char *src, int line, int col)
{
	lex_init(lx, path, src);
	lx->line = line;
	lx->col = col;
}
