/* The escape pass, what may wait (SPEC 12, nowait): which functions and
 * blocks may switch task, from the roots (yield, sleep, wait_*, channel
 * operations, select, spawn, the end of a taskgroup, a `waits` C function)
 * through every call, and the error where a nowait function or block would.
 * Not about memory: INVARIANTS section 8 lists its errors as `other`. */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "esc_int.h"

/* ---- may-wait: a function waits where another task
 * of its thread may run before it goes on. A bit per function, computed in
 * the summaries' fixpoint (a callee's bit is read as it stands and the walk
 * repeats until none changes), with where and why for the messages. */
/* "calls f (line 3), which calls g (lib/x.gx:7), which waits at sleep
 * (line 9)": the chain from a place to the first wait, lines in file of
 * ref given bare */
static void wait_chain(char *buf, size_t size, const struct node *ref, const struct node *at0, const struct sym *via0,
                       const char *what0)
{
	const struct node *at = at0;
	const struct sym *via = via0;
	const char *what = what0;
	size_t len = 0;
	int hops = 0;

	buf[0] = '\0';
	for (;;) {
		char where[300];

		if (strcmp(src_name(at->line), src_name(ref->line)) == 0)
			snprintf(where, sizeof where, "line %d", src_line(at->line));
		else
			snprintf(where, sizeof where, "%s:%d", src_name(at->line), src_line(at->line));
		if (len < size)
			len += (size_t)snprintf(buf + len, size - len, via ? "%scalls %s (%s)" : "%swaits at %s (%s)",
			                        hops ? ", which " : "", via ? via->name : what, where);
		if (!via || !via->waits || ++hops >= 32)
			return;
		at = via->wait_why.at;
		what = via->wait_why.what;
		via = via->wait_why.via;
	}
}

void mark_wait(struct esc *s, const struct node *at, const struct sym *via, const char *what)
{
	if (s->report && s->nowait && !mkmuted("nowait")) { /* stage 2 */
		char chain[1024];

		wait_chain(chain, sizeof chain, s->nowait, at, via, what);
		if (s->nowait->kind == N_FN)
			cerr(s->c, at, E2015, "%s is nowait, but it may wait here: it %s", s->nowait->fn.name, chain);
		cerr(s->c, at, E2016, "this nowait block may wait here: it %s", chain);
	}
	if (!via && at->kind != N_CALL && s->fn && !s->fn->effect) { /* switching task is an effect (esc_pure.c; calls: call_effects) */
		char *w = arena_alloc(s->a, strlen(what) + sizeof "waits at ");

		strcpy(w, "waits at ");
		strcat(w, what);
		mark_effect(s, at, NULL, w);
	}
	if (!s->fn || s->fn->waits)
		return;
	s->fn->waits = 1;
	s->fn->wait_why.at = at;
	s->fn->wait_why.via = via;
	s->fn->wait_why.what = what;
	s->changed = 1;
}

static void call_waits_known(struct esc *s, const struct node *n, const struct sym *k)
{
	if (k->waits)
		mark_wait(s, n, k, NULL);
}

static int is_named(const char *m, const char *const *names)
{
	for (; *names; names++)
		if (strcmp(m, *names) == 0)
			return 1;
	return 0;
}

/* a call: a root, a call of a function that may wait, or one through a
 * value whose function isn't known (any of them may: stage 3 lets a type say) */
void call_waits(struct esc *s, const struct node *n)
{
	static const char *const waiting[] = { "yield", "sleep", "wait_read", "wait_write", "wait_read_for",
	                                       "wait_write_for", NULL };
	static const char *const chan_ops[] = { "send", "recv", "send_for", "recv_for", NULL };
	const struct node *callee = n->call.callee;
	const struct sym *y = callee->sym;

	if (n == s->selop)
		return;
	if (y && y->kind == SYM_BUILTIN) {
		if (is_named(y->name, waiting))
			mark_wait(s, n, NULL, y->name);
		return;
	}
	if (y && (y->kind == SYM_FN || y->kind == SYM_CFN)) { /* a fn C. waits only if declared waits */
		if (y->kind == SYM_CFN && y->decl && y->decl->fn.blocking)
			check_note_blocking();
		if (y->waits)
			mark_wait(s, n, y, NULL);
		return;
	}
	if (callee->kind == N_FIELD && callee->field.base->ty && callee->field.base->ty->kind == TY_CHAN &&
	    is_named(callee->field.name, chan_ops)) {
		mark_wait(s, n, NULL, "a channel operation");
		return;
	}
	if (callee->ty && callee->ty->kind == TY_FN && callee->ty->nowait && !mkmuted("nowaitcall"))
		return; /* a nowait fn type, or an interface's nowait method: it never waits (stage 3) */
	if (callee->ty && callee->ty->kind == TY_FN) {
		const struct sym *k;
		int bound;

		if (callee->kind == N_FIELD && callee->field.base->ty && callee->field.base->ty->kind == TY_IFACE)
			mark_wait(s, n, NULL, "a call through an interface");
		else if ((k = known_callee(n, &bound)) && k->kind == SYM_FN)
			call_waits_known(s, n, k);
		else
			mark_wait(s, n, NULL, "a call through a function value");
	}
}

/* gxc -a: for each function of the main file, whether and where it
 * allocates in its caller's arena (main: the program's), with the lines
 * that do. What it makes inside its own pools isn't listed: it is freed
 * before it returns. */
/* gxc -w: for each function of the main file, whether it may wait (other
 * tasks of its thread may run before it returns), and the chain to the
 * first wait: "calls f (line), which calls g (line), which sleeps (line)" */
void wait_report(FILE *o, const struct node *root)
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
		if (!y->waits) {
			fprintf(o, "%s: never waits\n", n->fn.name);
			continue;
		}
		fprintf(o, "%s: may wait", n->fn.name);
		for (v = y; v && v->waits && hops < 32; v = v->wait_why.via, hops++) {
			const struct node *at = v->wait_why.at;

			char where[300];

			if (strcmp(src_name(at->line), src_name(n->line)) == 0) /* the same file: the line is enough */
				snprintf(where, sizeof where, "line %d", src_line(at->line));
			else
				snprintf(where, sizeof where, "%s:%d", src_name(at->line), src_line(at->line));
			if (v->wait_why.via)
				fprintf(o, "%s calls %s (%s)", hops ? ", which" : ":", v->wait_why.via->name, where);
			else
				fprintf(o, "%s %s (%s)", hops ? ", which waits at" : ": waits at", v->wait_why.what, where);
		}
		fputc('\n', o);
	}
}
