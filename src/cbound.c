/* gxc -u: every place a program crosses into C, the program's claims that
 * gxc can't check (SPEC 11): one line per site, file:line:col: kind: what,
 * in source order, over the program and every module it imports (grep the
 * file names to keep one). Read from the checked tree, so string(p) of a C
 * pointer is told from string(bytes); generic functions are read once, as
 * checked, not per instance. */
#include <stdio.h>
#include <string.h>

#include "cbound.h"
#include "escape.h"

static FILE *out;

static void site(const struct node *n, const char *kind, const char *fmt, const char *arg)
{
	fprintf(out, "%s:%d:%d: %s: ", src_name(n->line), src_line(n->line), n->col, kind);
	fprintf(out, fmt, arg);
	fputc('\n', out);
}

/* raw C: how many lines, and its first line with something on it */
static void cblock(const struct node *n)
{
	const char *t = n->raw.text, *p;
	int lines = 1;
	size_t len;
	char first[64];

	for (p = t; (p = strchr(p, '\n')); p++)
		lines++;
	while (*t == '{' || *t == ' ' || *t == '\t' || *t == '\n' || *t == '\r')
		t++;
	for (len = 0; t[len] && t[len] != '\n' && len < sizeof first - 1; len++)
		first[len] = t[len];
	first[len] = '\0';
	fprintf(out, "%s:%d:%d: C block: %d line%s: %s\n", src_name(n->line), src_line(n->line), n->col, lines,
	        lines == 1 ? "" : "s", first);
}

static const char *tyname(const struct type *t)
{
	return t && t->name ? t->name : "?";
}

static void walk(const struct node *n);

static void walk_list(const struct node *n)
{
	for (; n; n = n->next)
		walk(n);
}

/* the generic function's checked body, or n (as gxc -i reads it) */
static const struct node *checked(const struct node *n)
{
	const struct node *g;

	if (n->kind != N_FN || !n->fn.generic)
		return n;
	for (g = check_generic_bodies(); g; g = g->next)
		if (g->line == n->line && g->col == n->col)
			return g;
	return n;
}

static void call(const struct node *n)
{
	const struct node *callee = n->call.callee, *arg = n->call.args;
	const struct sym *y = callee->sym;

	if (y && y->kind == SYM_CFN) {
		if (!(y->decl && y->decl->fn.body)) /* not a C function defined in G */
			site(n, "C call", "C.%s", y->name);
	} else if (y && y->kind == SYM_TYPE && n->ty == &ty_string && arg &&
	           (arg->next || arg->ty->kind == TY_PTR || is_ptropt(arg->ty))) {
		site(n, "C memory", arg->next ? "string(p, n): copies n bytes from %s" : "string(p): wraps %s, no copy",
		     tyname(arg->ty));
	} else if (y && y->kind == SYM_BUILTIN && strcmp(y->name, "cview") == 0) {
		site(n, "C memory", "cview(p, n): views n bytes at %s, no copy", tyname(arg ? arg->ty : NULL));
	} else if (callee->kind == N_FIELD && callee->field.base->ty && (!y || y->kind == SYM_BUILTIN)) {
		const struct type *bt = callee->field.base->ty;

		if (strcmp(callee->field.name, "cstr") == 0 && bt == &ty_string)
			site(n, "to C", "%s", "s.cstr(): a G string's bytes as a &C.char");
		else if (strcmp(callee->field.name, "cptr") == 0 && bt->kind == TY_SLICE)
			site(n, "to C", "xs.cptr(): a %s's elements as a C pointer", tyname(bt));
	}
	if (!(y && y->kind == SYM_CFN)) /* C.name called: not a callback */
		walk(callee);
	walk_list(arg);
}

static void walk(const struct node *n)
{
	const struct node *d;

	if (!n)
		return;
	switch (n->kind) {
	case N_INCLUDE:
		site(n, "include", "%s", n->raw.text);
		break;
	case N_LINK:
		site(n, "link", "-l%s", n->raw.text);
		break;
	case N_CBLOCK:
		cblock(n);
		break;
	case N_CFN:
		if (n->fn.body) {
			site(n, "C calls G", "fn C.%s: defined in G, callable from C", n->fn.name);
			walk(n->fn.body);
		} else {
			site(n, "declaration", "fn C.%s: a C function's signature", n->fn.name);
		}
		break;
	case N_CCONST:
		site(n, "declaration", "const C.%s: a C constant's type", n->param.name);
		break;
	case N_CTYPE:
		site(n, "declaration", "type C.%s: a C callback type", n->param.name);
		break;
	case N_FN:
		if (n->fn.inst) /* a generic's instance: its template is read */
			break;
		if (n->fn.generic && (d = checked(n)) != n) {
			walk(d);
			break;
		}
		walk(n->fn.body);
		break;
	case N_STRUCT:
		if (n->struct_.c)
			site(n, "declaration", n->struct_.c == 1 ? "struct C.%s: a C struct's fields" :
			                                          "type C.%s: a C typedef's fields", n->struct_.name);
		break;
	case N_PCAST:
		/* pointers become &void implicitly (safe); the other way is the claim */
		if (!is_voidp(n->ty) && !(is_ptropt(n->ty) && n->ty->elem->elem == &ty_void))
			site(n, "conversion", "%s(p): unchecked", tyname(n->ty));
		walk(n->unary.operand);
		break;
	case N_FIELD:
		if (n->sym && n->sym->kind == SYM_CFN && !(n->sym->decl && n->sym->decl->fn.body))
			site(n, "C callback", "C.%s as a function value", n->field.name);
		walk(n->field.base);
		break;
	case N_CALL:
		call(n);
		break;
	case N_BLOCK:
		walk_list(n->block.stmts);
		break;
	case N_LET:
		walk(n->let.value);
		break;
	case N_CONST:
		walk(n->cst.value);
		break;
	case N_ASSIGN:
	case N_BINARY:
		walk(n->bin.lhs);
		walk(n->bin.rhs);
		break;
	case N_INCDEC: case N_UNARY: case N_PROP: case N_WRAP:
		walk(n->unary.operand);
		break;
	case N_IF:
	case N_COND:
		walk(n->if_.bind);
		walk(n->if_.cond);
		walk(n->if_.then);
		walk(n->if_.els);
		break;
	case N_FOR:
		walk(n->for_.cond);
		walk(n->for_.lo);
		walk(n->for_.hi);
		walk(n->for_.coll);
		walk(n->for_.body);
		break;
	case N_RETURN:
		walk(n->return_.value);
		break;
	case N_DEFER:
	case N_SPAWN:
		walk(n->defer_.body);
		break;
	case N_POOL:
	case N_GROUP:
		walk(n->pool_.body);
		break;
	case N_MATCH:
		walk(n->match.expr);
		walk_list(n->match.arms);
		break;
	case N_SELECT: /* the arms' operations (a v := ch.recv() opens its body), then bodies */
		for (const struct node *x = n->match.arms; x; x = x->next) {
			if (x->arm.pats && x->arm.pats->kind != N_LET)
				walk(x->arm.pats);
			walk(x->arm.body);
		}
		break;
	case N_ARM:
		walk(n->arm.body);
		break;
	case N_INDEX:
		walk(n->index.base);
		walk(n->index.index);
		break;
	case N_SLICE:
		walk(n->slice.base);
		walk(n->slice.lo);
		walk(n->slice.hi);
		break;
	case N_INTERP:
		walk_list(n->interp.parts);
		break;
	case N_FMT:
		walk(n->fmt.expr);
		break;
	case N_OR:
		walk(n->or_.expr);
		walk(n->or_.block);
		break;
	case N_SLIT:
		for (d = n->slit.inits; d; d = d->next)
			walk(d->finit.value);
		break;
	case N_ALIT:
		walk_list(n->alit.elems);
		break;
	case N_MLIT:
		walk_list(n->mlit.keys);
		walk_list(n->mlit.vals);
		break;
	default:
		break;
	}
}

void cbound_report(FILE *o, const struct node *root)
{
	out = o;
	walk_list(root->root.items);
}
