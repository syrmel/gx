#ifndef LEX_H
#define LEX_H
#include <stddef.h>

/* Single source of truth for token kinds: X(name, display text). */
#define TOKENS(X) \
	X(END, "end of file") X(IDENT, "identifier") X(INT, "integer") \
	X(FLOAT, "float") X(STRING, "string") X(CHAR, "char") \
	X(INCLUDE, "#include") X(LINK, "#link") X(SETTING, "#setting") X(CBLOCK, "C block") \
	X(LPAREN, "(") X(RPAREN, ")") X(LBRACE, "{") X(RBRACE, "}") \
	X(LBRACK, "[") X(RBRACK, "]") X(COMMA, ",") X(SEMI, ";") \
	X(COLON, ":") X(DECLARE, ":=") X(ASSIGN, "=") X(DOT, ".") \
	X(DOTDOT, "..") X(ELLIPSIS, "...") X(QUESTION, "?") \
	X(PLUS, "+") X(MINUS, "-") X(STAR, "*") X(SLASH, "/") \
	X(PERCENT, "%") X(INC, "++") X(DEC, "--") \
	X(ADD_ASSIGN, "+=") X(SUB_ASSIGN, "-=") X(MUL_ASSIGN, "*=") \
	X(DIV_ASSIGN, "/=") X(MOD_ASSIGN, "%=") X(AND_ASSIGN, "&=") X(OR_ASSIGN, "|=") \
	X(XOR_ASSIGN, "^=") X(SHL_ASSIGN, "<<=") X(SHR_ASSIGN, ">>=") \
	X(ADDW, "+%") X(SUBW, "-%") X(MULW, "*%") \
	X(ADDW_ASSIGN, "+%=") X(SUBW_ASSIGN, "-%=") X(MULW_ASSIGN, "*%=") \
	X(EQ, "==") X(NE, "!=") X(LT, "<") X(LE, "<=") X(GT, ">") \
	X(GE, ">=") X(NOT, "!") X(ANDAND, "&&") X(OROR, "||") \
	X(AMP, "&") X(PIPE, "|") X(CARET, "^") X(TILDE, "~") \
	X(SHL, "<<") X(SHR, ">>") X(COMMENT, "comment")

#define KEYWORDS(X) \
	X(BREAK, "break") X(CHAN, "chan") X(CONST, "const") X(CONTINUE, "continue") X(DEFER, "defer") \
	X(ELSE, "else") X(ENUM, "enum") X(FALSE, "false") X(FN, "fn") X(FOR, "for") X(GROUP, "taskgroup") \
	X(IF, "if") X(IMPORT, "import") X(IN, "in") X(INTERFACE, "interface") X(MAP, "map") X(MATCH, "match") X(MUT, "mut") X(NONE, "none") X(OR, "or") X(POOL, "pool") \
	X(PUB, "pub") \
	X(RETURN, "return") X(SELECT, "select") X(SPAWN, "spawn") X(STRUCT, "struct") X(TRUE, "true") \
	X(TYPE, "type")

enum tok_kind {
#define X(n, s) T_##n,
	TOKENS(X)
#undef X
#define X(n, s) K_##n,
	KEYWORDS(X)
#undef X
	T__COUNT
};

struct token {
	enum tok_kind kind;
	const char *start; /* points into the source buffer */
	size_t len;        /* 0 for inserted SEMI and END */
	int line, col;
};

struct lexer {
	const char *path, *p;
	int line, col;
	enum tok_kind last; /* drives semicolon insertion */
	int comments;       /* return comments as T_COMMENT tokens (the formatter); they never
	                       affect semicolon insertion */
};

void lex_init(struct lexer *lx, const char *path, const char *src);
void lex_init_at(struct lexer *lx, const char *path, const char *src, int line, int col);
struct token lex_next(struct lexer *lx);
const char *tok_name(enum tok_kind k);
const char *tok_text(enum tok_kind k);

#endif
