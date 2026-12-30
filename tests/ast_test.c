/* Builds the AST for a small program by hand and dumps it.
 * Golden: tests/ast/hand.ast. Corresponds to:
 *
 *   #include <stdio.h>
 *   fn C.printf(fmt &C.char, ...) int
 *   fn main() {
 *       mut n := 0x2a
 *       if n >= 43 && !false { C.printf("%d\n", n) } else { n += 1 }
 *       for i in 0..10 { n++ }
 *       return
 *   }
 */
#include <stdarg.h>
#include <stdio.h>
#include "ast.h"
#include "util.h"

#define END ((struct node *)0)

static struct arena A;

static struct node *mk(enum node_kind k)
{
	return node_new(&A, k, 1, 1);
}

static struct node *list(struct node *first, ...)
{
	va_list ap;
	struct node *n = first, *next;

	va_start(ap, first);
	while (n && (next = va_arg(ap, struct node *)) != END) {
		n->next = next;
		n = next;
	}
	va_end(ap);
	return first;
}

static struct node *ident(enum node_kind k, const char *s)
{
	struct node *n = mk(k);

	n->ident.name = s;
	return n;
}

static struct node *raw(enum node_kind k, const char *s)
{
	struct node *n = mk(k);

	n->raw.text = s;
	return n;
}

static struct node *bin(enum node_kind k, enum tok_kind op, struct node *l, struct node *r)
{
	struct node *n = mk(k);

	n->bin.op = op;
	n->bin.lhs = l;
	n->bin.rhs = r;
	return n;
}

static struct node *un(enum node_kind k, enum tok_kind op, struct node *x)
{
	struct node *n = mk(k);

	n->unary.op = op;
	n->unary.operand = x;
	return n;
}

static struct node *block(struct node *stmts)
{
	struct node *n = mk(N_BLOCK);

	n->block.stmts = stmts;
	return n;
}

int main(void)
{
	struct node *fmt, *cfn, *let, *call, *ifs, *fals, *forn, *mainfn, *root, *callee, *ptr;

	arena_init(&A);

	ptr = mk(N_TPTR);
	ptr->type.elem = ident(N_TCNAME, "char");
	fmt = mk(N_PARAM);
	fmt->param.name = "fmt";
	fmt->param.type = ptr;
	cfn = mk(N_CFN);
	cfn->fn.name = "printf";
	cfn->fn.params = fmt;
	cfn->fn.variadic = 1;
	cfn->fn.ret = ident(N_TNAME, "int");

	let = mk(N_LET);
	let->let.name = "n";
	let->let.is_mut = 1;
	let->let.value = raw(N_INT, "0x2a");

	callee = mk(N_FIELD);
	callee->field.base = ident(N_IDENT, "C");
	callee->field.name = "printf";
	call = mk(N_CALL);
	call->call.callee = callee;
	call->call.args = list(raw(N_STR, "\"%d\\n\""), ident(N_IDENT, "n"), END);

	fals = mk(N_BOOL);
	fals->bool_.value = 0;
	ifs = mk(N_IF);
	ifs->if_.cond = bin(N_BINARY, T_ANDAND,
	                    bin(N_BINARY, T_GE, ident(N_IDENT, "n"), raw(N_INT, "43")),
	                    un(N_UNARY, T_NOT, fals));
	ifs->if_.then = block(call);
	ifs->if_.els = block(bin(N_ASSIGN, T_ADD_ASSIGN, ident(N_IDENT, "n"), raw(N_INT, "1")));

	forn = mk(N_FOR);
	forn->for_.var = "i";
	forn->for_.lo = raw(N_INT, "0");
	forn->for_.hi = raw(N_INT, "10");
	forn->for_.body = block(un(N_INCDEC, T_INC, ident(N_IDENT, "n")));

	mainfn = mk(N_FN);
	mainfn->fn.name = "main";
	mainfn->fn.body = block(list(let, ifs, forn, mk(N_RETURN), END));

	root = mk(N_ROOT);
	root->root.items = list(raw(N_INCLUDE, "#include <stdio.h>"), cfn, mainfn, END);

	ast_dump(stdout, root);
	arena_free(&A);
	if (fflush(stdout) == EOF || ferror(stdout))
		die("error writing stdout");
	return 0;
}
