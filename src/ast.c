#include <stdio.h>
#include <string.h>
#include "ast.h"
#include "types.h"
#include "util.h"

struct node *node_new(struct arena *a, enum node_kind k, int line, int col)
{
	struct node *n = ARENA_NEW(a, struct node);

	n->kind = k;
	n->line = line;
	n->col = col;
	return n;
}

static void dump(FILE *o, const struct node *n, int d);

static const char **srcs;
static int nsrcs, capsrcs;

int src_add(const char *path)
{
	if (nsrcs >= (1 << (31 - LINE_SHIFT)) - 1)
		die("too many source files");
	if (nsrcs == capsrcs) {
		capsrcs = capsrcs ? capsrcs * 2 : 8;
		srcs = xrealloc(srcs, (size_t)capsrcs * sizeof *srcs);
	}
	srcs[nsrcs] = path;
	return nsrcs++;
}

int src_find(const char *path)
{
	int i;

	for (i = 0; i < nsrcs; i++)
		if (strcmp(srcs[i], path) == 0)
			return i;
	return -1;
}

int src_count(void) { return nsrcs; }
const char *src_path(int index) { return srcs[index]; }
const char *src_name(int line) { return nsrcs ? srcs[line >> LINE_SHIFT] : "?"; }
int src_line(int line) { return line & LINE_MASK; }

int src_msun;
int src_whatwg;

static void indent(FILE *o, int d)
{
	while (d-- > 0)
		fputs("  ", o);
}

static void quoted(FILE *o, const char *s)
{
	fputc('"', o);
	for (; *s; s++) {
		switch (*s) {
		case '\n': fputs("\\n", o); break;
		case '\t': fputs("\\t", o); break;
		case '\\': fputs("\\\\", o); break;
		case '"':  fputs("\\\"", o); break;
		default:   fputc(*s, o);
		}
	}
	fputc('"', o);
}

static void list_inline(FILE *o, const struct node *n, int d)
{
	for (; n; n = n->next) {
		fputc(' ', o);
		dump(o, n, d);
	}
}

static void list_lines(FILE *o, const struct node *n, int d)
{
	for (; n; n = n->next) {
		fputc('\n', o);
		indent(o, d);
		dump(o, n, d);
	}
}

static void wrap1(FILE *o, const char *head, const struct node *a, int d)
{
	fprintf(o, "(%s ", head);
	dump(o, a, d);
	fputc(')', o);
}

static void wrap2(FILE *o, const char *head, const struct node *a, const struct node *b, int d)
{
	fprintf(o, "(%s ", head);
	dump(o, a, d);
	fputc(' ', o);
	dump(o, b, d);
	fputc(')', o);
}

/* [T U:ordered] */
static void dump_tparams(FILE *o, const struct node *p, int d)
{
	(void)d;
	if (!p)
		return;
	fputc('[', o);
	for (; p; p = p->next) {
		fputs(p->param.name, o);
		if (p->param.type)
			fprintf(o, ":%s", p->param.type->ident.name);
		if (p->next)
			fputc(' ', o);
	}
	fputs("] ", o);
}

static void dump_node(FILE *o, const struct node *n, int d)
{
	const struct node *p;

	switch (n->kind) {
	case N_ROOT:
		fputs("(root", o);
		list_lines(o, n->root.items, d + 1);
		fputc(')', o);
		break;
	case N_IMPORT:
		fputs("(import ", o);
		if (n->raw.name)
			fprintf(o, "%s ", n->raw.name);
		quoted(o, n->raw.text);
		fputc(')', o);
		break;
	case N_INCLUDE:
		fputs("(include ", o);
		quoted(o, n->raw.text);
		fputc(')', o);
		break;
	case N_CBLOCK:
		fputs("(c ", o);
		quoted(o, n->raw.text);
		fputc(')', o);
		break;
	case N_FN:
	case N_CFN:
		fprintf(o, "(%s%s%s%s%s ", n->fn.waits ? "waits " : "", n->pub ? "pub " : "", n->fn.noalloc ? "noalloc " : "",
		        n->fn.nowait ? "nowait " : "", n->kind == N_FN ? "fn" : "cfn");
		if (n->fn.recv) {
			dump(o, n->fn.recv, d);
			fputc(' ', o);
		}
		fprintf(o, "%s ", n->fn.name);
		dump_tparams(o, n->fn.tparams, d);
		fputc('(', o);
		for (p = n->fn.params; p; p = p->next) {
			if (p != n->fn.params)
				fputc(' ', o);
			dump(o, p, d);
		}
		if (n->fn.variadic)
			fputs(n->fn.params ? " ..." : "...", o);
		fputs(") ", o);
		if (n->fn.ret)
			dump(o, n->fn.ret, d);
		else
			fputs("void", o);
		if (n->fn.body) {
			fputc(' ', o);
			dump(o, n->fn.body, d);
		}
		fputc(')', o);
		break;
	case N_PARAM:
		if (n->param.is_mut)
			fputs("(mut ", o);
		wrap1(o, n->param.name, n->param.type, d);
		if (n->param.is_mut)
			fputc(')', o);
		break;
	case N_TNAME:
	case N_IDENT:
		if (n->ident.mod)
			fprintf(o, "%s.", n->ident.mod);
		fputs(n->ident.name, o);
		if (n->ident.targs) {
			fputc('[', o);
			for (p = n->ident.targs; p; p = p->next) {
				dump(o, p, d);
				if (p->next)
					fputc(' ', o);
			}
			fputc(']', o);
		}
		break;
	case N_TCNAME:
		fprintf(o, "C.%s", n->ident.name);
		break;
	case N_TPTR:   wrap1(o, "&", n->type.elem, d); break;
	case N_TSLICE: wrap1(o, "[]", n->type.elem, d); break;
	case N_TCHAN: wrap1(o, "chan", n->type.elem, d); break;
	case N_TOPT:   wrap1(o, "?", n->type.elem, d); break;
	case N_TRES:
		if (n->type.elem)
			wrap1(o, "!", n->type.elem, d);
		else
			fputs("(! void)", o);
		break;
	case N_TMAP:   wrap2(o, "map", n->type.key, n->type.elem, d); break;
	case N_TFN:
		fputs("(fn-type (", o);
		for (p = n->fn.params; p; p = p->next) {
			if (p != n->fn.params)
				fputc(' ', o);
			dump(o, p, d);
		}
		fputs(") ", o);
		if (n->fn.ret)
			dump(o, n->fn.ret, d);
		else
			fputs("void", o);
		fputc(')', o);
		break;
	case N_BLOCK:
		fputs(n->block.nowait ? "(nowait-block" : "(block", o);
		list_lines(o, n->block.stmts, d + 1);
		fputc(')', o);
		break;
	case N_LET:
		fprintf(o, "(let %s%s ", n->let.is_mut ? "mut " : "", n->let.name);
		dump(o, n->let.value, d);
		fputc(')', o);
		break;
	case N_ASSIGN:
	case N_BINARY:
		wrap2(o, tok_text(n->bin.op), n->bin.lhs, n->bin.rhs, d);
		break;
	case N_INCDEC:
	case N_UNARY:
		wrap1(o, tok_text(n->unary.op), n->unary.operand, d);
		break;
	case N_IF:
		fputs("(if ", o);
		if (n->if_.bind)
			fprintf(o, "%s := ", n->if_.bind->let.name);
		dump(o, n->if_.cond, d);
		fputc(' ', o);
		dump(o, n->if_.then, d);
		fputc(' ', o);
		if (n->if_.els)
			dump(o, n->if_.els, d);
		else
			fputs("nil", o);
		fputc(')', o);
		break;
	case N_FOR:
		if (n->for_.coll) {
			fprintf(o, "(for-each %s%s%s ", n->for_.idx ? n->for_.idx : "", n->for_.idx ? " " : "", n->for_.var);
			dump(o, n->for_.coll, d);
			fputc(' ', o);
		} else if (n->for_.var) {
			fprintf(o, "(for-in %s ", n->for_.var);
			dump(o, n->for_.lo, d);
			fputc(' ', o);
			dump(o, n->for_.hi, d);
			fputc(' ', o);
		} else if (n->for_.cond) {
			fputs("(while ", o);
			dump(o, n->for_.cond, d);
			fputc(' ', o);
		} else {
			fputs("(loop ", o);
		}
		dump(o, n->for_.body, d);
		fputc(')', o);
		break;
	case N_RETURN:
		fputs("(return", o);
		if (n->return_.value) {
			fputc(' ', o);
			dump(o, n->return_.value, d);
		}
		fputc(')', o);
		break;
	case N_BREAK:    fputs("(break)", o); break;
	case N_CONTINUE: fputs("(continue)", o); break;
	case N_INT:
	case N_FLOAT:
	case N_STR:
	case N_CHAR:
		fputs(n->raw.text, o);
		break;
	case N_BOOL:
		fputs(n->bool_.value ? "true" : "false", o);
		break;
	case N_CALL:
		fputs("(call ", o);
		dump(o, n->call.callee, d);
		list_inline(o, n->call.args, d);
		fputc(')', o);
		break;
	case N_SLICE:
		fputs("(slice ", o);
		dump(o, n->slice.base, d);
		fputc(' ', o);
		if (n->slice.lo)
			dump(o, n->slice.lo, d);
		else
			fputs("nil", o);
		fputc(' ', o);
		if (n->slice.hi)
			dump(o, n->slice.hi, d);
		else
			fputs("nil", o);
		fputc(')', o);
		break;
	case N_INTERP:
		fputs("(interp", o);
		list_inline(o, n->interp.parts, d);
		fputc(')', o);
		break;
	case N_NONE:
		fputs("none", o);
		break;
	case N_PROP:
		wrap1(o, "prop", n->unary.operand, d);
		break;
	case N_WRAP:
		wrap1(o, "some", n->unary.operand, d);
		break;
	case N_PCAST:
		wrap1(o, "pcast", n->unary.operand, d);
		break;
	case N_OR:
		if (n->or_.name) {
			char label[96];

			snprintf(label, sizeof label, "or %s", n->or_.name);
			wrap2(o, label, n->or_.expr, n->or_.block, d);
		} else {
			wrap2(o, "or", n->or_.expr, n->or_.block, d);
		}
		break;
	case N_STRUCT:
		fprintf(o, "(%s%s%s", n->pub ? "pub " : "", n->struct_.c == 2 ? "type C." : n->struct_.c ? "struct C." : "struct ",
		        n->struct_.name);
		if (n->struct_.tparams) {
			fputc(' ', o);
			dump_tparams(o, n->struct_.tparams, d);
		}
		list_inline(o, n->struct_.fields, d);
		fputc(')', o);
		break;
	case N_FINIT:
		wrap1(o, n->finit.name, n->finit.value, d);
		break;
	case N_ENUM:
		fprintf(o, "(%senum %s", n->pub ? "pub " : "", n->enum_.name);
		for (p = n->enum_.variants; p; p = p->next) {
			fprintf(o, " (%s", p->struct_.name);
			list_inline(o, p->struct_.fields, d);
			fputc(')', o);
		}
		fputc(')', o);
		break;
	case N_IFACE:
		fprintf(o, "(%sinterface %s", n->pub ? "pub " : "", n->enum_.name);
		list_lines(o, n->enum_.variants, d + 1);
		fputc(')', o);
		break;
	case N_MATCH:
		fputs("(match ", o);
		dump(o, n->match.expr, d);
		list_lines(o, n->match.arms, d + 1);
		fputc(')', o);
		break;
	case N_SELECT:
		fputs("(select", o);
		list_lines(o, n->match.arms, d + 1);
		fputc(')', o);
		break;
	case N_ARM:
		fputs(n->arm.is_else == 2 ? "(after" : n->arm.is_else ? "(else" : "(arm", o);
		list_inline(o, n->arm.pats, d);
		fputc(' ', o);
		dump(o, n->arm.body, d);
		fputc(')', o);
		break;
	case N_SLIT:
		fprintf(o, "(lit %s%s%s%s%s", n->slit.mod ? n->slit.mod : "", n->slit.mod ? "." : "", n->slit.name,
		        n->slit.variant ? "." : "", n->slit.variant ? n->slit.variant : "");
		if (n->slit.targs) {
			fputs(" [", o);
			for (p = n->slit.targs; p; p = p->next) {
				dump(o, p, d);
				if (p->next)
					fputc(' ', o);
			}
			fputc(']', o);
		}
		list_inline(o, n->slit.inits, d);
		fputc(')', o);
		break;
	case N_ALIT:
		fputs(n->alit.list ? "(list " : "(array ", o);
		if (n->alit.type)
			dump(o, n->alit.type, d);
		else
			fputs("nil", o);
		list_inline(o, n->alit.elems, d);
		fputc(')', o);
		break;
	case N_DEFER:
	case N_SPAWN:
		wrap1(o, n->kind == N_DEFER ? "defer" : "spawn", n->defer_.body, d);
		break;
	case N_LINK:
		fprintf(o, "(link %s)", n->raw.text);
		break;
	case N_SETTING:
		fprintf(o, "(%s %s)", n->raw.name, n->raw.text);
		break;
	case N_CTYPE:
		fprintf(o, "(ctype %s ", n->param.name);
		dump(o, n->param.type, d);
		fputc(')', o);
		break;
	case N_CCONST:
		fprintf(o, "(cconst %s ", n->param.name);
		dump(o, n->param.type, d);
		fputc(')', o);
		break;
	case N_POOL:
	case N_GROUP:
		if (n->kind == N_GROUP && n->pool_.timeout) { /* (taskgroup (opts timeout [grace]) body) */
			fputs("(taskgroup (opts ", o);
			dump(o, n->pool_.timeout, d);
			if (n->pool_.grace) {
				fputc(' ', o);
				dump(o, n->pool_.grace, d);
			}
			fputs(") ", o);
			dump(o, n->pool_.body, d);
			fputc(')', o);
			break;
		}
		wrap1(o, n->kind == N_POOL ? "pool" : "taskgroup", n->pool_.body, d);
		break;
	case N_CONST:
		fprintf(o, "(%sconst %s ", n->pub ? "pub " : "", n->cst.name);
		if (n->cst.type) {
			dump(o, n->cst.type, d);
			fputc(' ', o);
		}
		dump(o, n->cst.value, d);
		fputc(')', o);
		break;
	case N_MLIT: {
		const struct node *k, *v;

		fputs("(map-lit ", o);
		if (n->mlit.type)
			dump(o, n->mlit.type, d);
		else /* cell(v): made by the checker, typed by ->ty alone */
			fputs(n->ty ? n->ty->name : "?", o);
		for (k = n->mlit.keys, v = n->mlit.vals; k && v; k = k->next, v = v->next) {
			fputs(" (", o);
			dump(o, k, d);
			fputc(' ', o);
			dump(o, v, d);
			fputc(')', o);
		}
		fputc(')', o);
		break;
	}
	case N_COND:
		fputs("(if-expr ", o);
		dump(o, n->if_.cond, d);
		fputc(' ', o);
		dump(o, n->if_.then, d);
		fputc(' ', o);
		dump(o, n->if_.els, d);
		fputc(')', o);
		break;
	case N_FMT:
		fputs("(fmt ", o);
		dump(o, n->fmt.expr, d);
		fprintf(o, " %s%s", n->fmt.left ? "-" : "", n->fmt.zero ? "0" : "");
		if (n->fmt.width)
			fprintf(o, "%d", n->fmt.width);
		if (n->fmt.prec >= 0)
			fprintf(o, ".%d", n->fmt.prec);
		if (n->fmt.verb)
			fputc(n->fmt.verb, o);
		fputc(')', o);
		break;
	case N_INDEX:
		if (!n->index.index) { /* c[], before the checker gives it the cell's key */
			fputs("(index ", o);
			dump(o, n->index.base, d);
			fputs(" [])", o);
			break;
		}
		wrap2(o, "index", n->index.base, n->index.index, d);
		break;
	case N_FIELD:
		fputs("(. ", o);
		dump(o, n->field.base, d);
		fprintf(o, " %s", n->field.name);
		if (n->field.targs) {
			fputc('[', o);
			for (p = n->field.targs; p; p = p->next) {
				dump(o, p, d);
				if (p->next)
					fputc(' ', o);
			}
			fputc(']', o);
		}
		fputc(')', o);
		break;
	case N__COUNT:
		die("ast_dump: invalid node kind");
	}
}

void ast_dump(FILE *out, const struct node *root)
{
	dump(out, root, 0);
	fputc('\n', out);
}

/* Nodes live in the arena: fail the build if they ever need stricter alignment. */
struct node_align_probe { char c; struct node n; };
_Static_assert(offsetof(struct node_align_probe, n) <= ARENA_ALIGN,
               "struct node needs stricter alignment than the arena provides");

static int show_types;

static void dump(FILE *o, const struct node *n, int d)
{
	dump_node(o, n, d);
	if (show_types && n->ty && n->kind >= N_IDENT)
		fprintf(o, ":%s", n->ty->name);
}

void ast_dump_typed(FILE *out, const struct node *root)
{
	show_types = 1;
	ast_dump(out, root);
	show_types = 0;
}

/* ---- deep copy ----
 * The checker rewrites trees as it types them (constants become literals,
 * conversions become PCAST/WRAP nodes), so each instance of a generic is
 * checked on a fresh copy of the declaration. */

static struct node *clone_list(struct arena *a, const struct node *n)
{
	struct node *head = NULL, **tail = &head;

	for (; n; n = n->next) {
		*tail = ast_clone(a, n);
		tail = &(*tail)->next;
	}
	return head;
}

#define CL(f) (c->f = clone_list(a, n->f))
#define C1(f) (c->f = n->f ? ast_clone(a, n->f) : NULL)

struct node *ast_clone(struct arena *a, const struct node *n)
{
	struct node *c;

	if (!n)
		return NULL;
	c = ARENA_NEW(a, struct node);
	*c = *n;
	c->next = NULL;
	c->ty = NULL;
	c->sym = NULL;
	switch (n->kind) {
	case N_ROOT: CL(root.items); break;
	case N_FN: case N_CFN: case N_TFN:
		CL(fn.params); C1(fn.ret); C1(fn.body); C1(fn.recv); CL(fn.tparams);
		break;
	case N_PARAM: case N_CCONST: case N_CTYPE: C1(param.type); break;
	case N_CONST: C1(cst.type); C1(cst.value); break;
	case N_STRUCT: CL(struct_.fields); CL(struct_.tparams); break;
	case N_ENUM: case N_IFACE: CL(enum_.variants); break;
	case N_FINIT: C1(finit.value); break;
	case N_SLIT: CL(slit.inits); CL(slit.targs); break;
	case N_MATCH: C1(match.expr); CL(match.arms); break;
	case N_SELECT: CL(match.arms); break;
	case N_ARM: CL(arm.pats); C1(arm.body); break;
	case N_ALIT: C1(alit.type); CL(alit.elems); break;
	case N_MLIT: C1(mlit.type); CL(mlit.keys); CL(mlit.vals); break;
	case N_TPTR: case N_TSLICE: case N_TOPT: case N_TRES: case N_TCHAN: C1(type.elem); break;
	case N_TMAP: C1(type.key); C1(type.elem); break;
	case N_TNAME: case N_IDENT: case N_TCNAME: CL(ident.targs); break;
	case N_BLOCK: CL(block.stmts); break;
	case N_LET: C1(let.value); break;
	case N_ASSIGN: case N_BINARY: C1(bin.lhs); C1(bin.rhs); break;
	case N_INCDEC: case N_UNARY: case N_PROP: case N_WRAP: case N_PCAST: C1(unary.operand); break;
	case N_IF: case N_COND: C1(if_.cond); C1(if_.then); C1(if_.els); break;
	case N_FOR: C1(for_.cond); C1(for_.lo); C1(for_.hi); C1(for_.coll); C1(for_.body); break;
	case N_RETURN: C1(return_.value); break;
	case N_DEFER: case N_SPAWN: C1(defer_.body); break;
	case N_POOL: case N_GROUP: C1(pool_.timeout); C1(pool_.grace); C1(pool_.body); break;
	case N_CALL: C1(call.callee); CL(call.args); break;
	case N_INDEX: C1(index.base); C1(index.index); break;
	case N_SLICE: C1(slice.base); C1(slice.lo); C1(slice.hi); break;
	case N_FIELD: C1(field.base); CL(field.targs); break;
	case N_INTERP: CL(interp.parts); break;
	case N_FMT: C1(fmt.expr); break;
	case N_OR: C1(or_.expr); C1(or_.block); c->or_.value = NULL; break;
	default: break; /* leaves: literals, names, BREAK, CONTINUE, NONE, INCLUDE, LINK, CBLOCK, IMPORT */
	}
	return c;
}

/* Calls f for each child of n (lists in order), as ast_clone copies them,
 * and for an if-binding's LET. */
#define E1(x) (n->x ? f(ctx, n->x, n) : (void)0)
#define EL(x) do { const struct node *k_; for (k_ = n->x; k_; k_ = k_->next) f(ctx, k_, n); } while (0)
void ast_each(const struct node *n, void (*f)(void *ctx, const struct node *child, const struct node *parent),
              void *ctx)
{
	switch (n->kind) {
	case N_ROOT: EL(root.items); break;
	case N_FN: case N_CFN: case N_TFN:
		EL(fn.params); E1(fn.ret); E1(fn.body); E1(fn.recv); EL(fn.tparams);
		break;
	case N_PARAM: case N_CCONST: case N_CTYPE: E1(param.type); break;
	case N_CONST: E1(cst.type); E1(cst.value); break;
	case N_STRUCT: EL(struct_.fields); EL(struct_.tparams); break;
	case N_ENUM: case N_IFACE: EL(enum_.variants); break;
	case N_FINIT: E1(finit.value); break;
	case N_SLIT: EL(slit.inits); EL(slit.targs); break;
	case N_MATCH: E1(match.expr); EL(match.arms); break;
	case N_SELECT: EL(match.arms); break;
	case N_ARM: EL(arm.pats); E1(arm.body); break;
	case N_ALIT: E1(alit.type); EL(alit.elems); break;
	case N_MLIT: E1(mlit.type); EL(mlit.keys); EL(mlit.vals); break;
	case N_TPTR: case N_TSLICE: case N_TOPT: case N_TRES: case N_TCHAN: E1(type.elem); break;
	case N_TMAP: E1(type.key); E1(type.elem); break;
	case N_TNAME: case N_IDENT: case N_TCNAME: EL(ident.targs); break;
	case N_BLOCK: EL(block.stmts); break;
	case N_LET: E1(let.value); break;
	case N_ASSIGN: case N_BINARY: E1(bin.lhs); E1(bin.rhs); break;
	case N_INCDEC: case N_UNARY: case N_PROP: case N_WRAP: case N_PCAST: E1(unary.operand); break;
	case N_IF: case N_COND: E1(if_.cond); E1(if_.bind); E1(if_.then); E1(if_.els); break;
	case N_FOR: E1(for_.cond); E1(for_.lo); E1(for_.hi); E1(for_.coll); E1(for_.body); break;
	case N_RETURN: E1(return_.value); break;
	case N_DEFER: case N_SPAWN: E1(defer_.body); break;
	case N_POOL: case N_GROUP: E1(pool_.timeout); E1(pool_.grace); E1(pool_.body); break;
	case N_CALL: E1(call.callee); EL(call.args); break;
	case N_INDEX: E1(index.base); E1(index.index); break;
	case N_SLICE: E1(slice.base); E1(slice.lo); E1(slice.hi); break;
	case N_FIELD: E1(field.base); EL(field.targs); break;
	case N_INTERP: EL(interp.parts); break;
	case N_FMT: E1(fmt.expr); break;
	case N_OR: E1(or_.expr); E1(or_.block); break;
	default: break;
	}
}
#undef E1
#undef EL
