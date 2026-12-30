/* The escape pass, what has effects (gxc -e, the editor's "// pure"): a
 * function is pure when calling it changes nothing a caller can see: no
 * I/O, no C call, no wait (another task runs), no write through a mut
 * parameter or receiver, and no call of a function that may. Reading,
 * allocating, failing (return error(...)) and panicking are not effects.
 * G has no mutable globals and the marks make what isn't mut read-only, so
 * a write a caller sees goes through a mut parameter: the signature says it
 * (mut_param). The rest is a bit per function in the summaries' fixpoint,
 * as may-wait (esc_wait.c), with where and why for the report. Inferred
 * only: nothing is refused. */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "esc_int.h"

void mark_effect(struct esc *s, const struct node *at, const struct sym *via, const char *what)
{
	if (!s->fn || s->fn->effect)
		return;
	s->fn->effect = 1;
	s->fn->effect_why.at = at;
	s->fn->effect_why.via = via;
	s->fn->effect_why.what = what;
	s->changed = 1;
}

/* fn's first mut parameter or receiver, or NULL (a copied one can't be
 * mut). Not a bit that spreads to callers: what a caller can give it to
 * write is its own local, which no one else sees, or what reached it
 * through a mut parameter of its own, which this says of it already. */
const struct node *mut_param(const struct node *fn)
{
	const struct node *p;

	if (fn->fn.recv && fn->fn.recv->param.is_mut)
		return fn->fn.recv;
	for (p = fn->fn.params; p; p = p->next)
		if (p->param.is_mut)
			return p;
	return NULL;
}

/* pure: no effect of its own or through what it calls, and no mut parameter */
int is_pure(const struct node *fn)
{
	return fn->sym && !fn->sym->effect && !mut_param(fn);
}

static int is_named(const char *m, const char *const *names)
{
	for (; *names; names++)
		if (strcmp(m, *names) == 0)
			return 1;
	return 0;
}

/* a call: a root (an effectful builtin, a C function, a channel operation,
 * a call through a value whose function isn't known), or a call of a
 * function that has effects */
void call_effects(struct esc *s, const struct node *n)
{
	static const char *const io[] = { "print", "println", "eprint", "eprintln", "flush",
	                                  "exit", "yield", "sleep", "wait_read", "wait_write", "wait_read_for",
	                                  "wait_write_for", "parallel", NULL };
	static const char *const chan_ops[] = { "send", "recv", "send_for", "recv_for", "close", NULL };
	const struct node *callee = n->call.callee;
	const struct sym *y = callee->sym, *k;
	int bound;

	if (s->fn && s->fn->effect)
		return;
	if (y && y->kind == SYM_BUILTIN) {
		if (is_named(y->name, io))
			mark_effect(s, n, y, NULL);
		return;
	}
	if (y && y->kind == SYM_CFN) {
		mark_effect(s, n, y, NULL);
		return;
	}
	if (y && y->kind == SYM_FN) {
		if (y->effect)
			mark_effect(s, n, y, NULL);
		return;
	}
	if (callee->kind == N_FIELD && callee->field.base->ty && callee->field.base->ty->kind == TY_CHAN &&
	    is_named(callee->field.name, chan_ops)) {
		mark_effect(s, n, NULL, "does a channel operation");
		return;
	}
	if (!callee->ty || callee->ty->kind != TY_FN)
		return;
	if (callee->kind == N_FIELD && callee->field.base->ty && callee->field.base->ty->kind == TY_IFACE)
		mark_effect(s, n, NULL, "calls through an interface");
	else if ((k = known_callee(n, &bound)) && k->kind == SYM_FN) {
		if (k->effect)
			mark_effect(s, n, k, NULL);
	} else
		mark_effect(s, n, NULL, "calls through a function value");
}

/* gxc -e: for each function of the main file, whether it is pure, or the
 * chain to its first effect: "calls f (line), which calls g (line), which
 * prints at println (line)" */
void effect_report(FILE *o, const struct node *root)
{
	const struct node *n;

	for (n = root->root.items; n; n = n->next) {
		const struct sym *y = n->sym, *v;
		int hops = 0;

		if (n->kind != N_FN || !n->fn.body || n->fn.generic || !y || !is_mainfile(n))
			continue;
		fprintf(o, "%s:%d: ", src_name(n->line), src_line(n->line));
		if (n->fn.recv)
			fprintf(o, "(%s) ", n->fn.recv->ty ? n->fn.recv->ty->name : "?");
		if (is_pure(n)) {
			fprintf(o, "%s: pure\n", n->fn.name);
			continue;
		}
		fprintf(o, "%s: has effects", n->fn.name);
		if (mut_param(n)) {
			const struct node *p = mut_param(n);

			fprintf(o, ": writes through mut %s (line %d)%s", p->param.name, src_line(p->line), y->effect ? ";" : "");
			if (!y->effect) {
				fputc('\n', o);
				continue;
			}
		}
		for (v = y; v && v->effect && hops < 32; v = v->effect_why.via, hops++) {
			const struct node *at = v->effect_why.at;
			char where[300];

			if (strcmp(src_name(at->line), src_name(n->line)) == 0) /* the same file: the line is enough */
				snprintf(where, sizeof where, "line %d", src_line(at->line));
			else
				snprintf(where, sizeof where, "%s:%d", src_name(at->line), src_line(at->line));
			if (v->effect_why.via)
				fprintf(o, "%s calls %s%s (%s)", hops ? ", which" : ":",
				        v->effect_why.via->kind == SYM_CFN ? "C." : "", v->effect_why.via->name, where);
			else
				fprintf(o, "%s %s (%s)", hops ? ", which" : ":", v->effect_why.what, where);
		}
		fputc('\n', o);
	}
}
