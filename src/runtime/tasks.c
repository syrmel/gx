/* ---- tasks ----
 * Coroutines on one thread, each with its own stack (mmap'd, a guard region
 * below it) and its own arena. A task runs until it waits (sleep, yield, a
 * group's end); the run queue is FIFO and timers fire in deadline order, so
 * a program's interleaving is deterministic. gxr_switch saves the running
 * context's callee-saved registers on its stack and resumes another's:
 * assembly on x86-64 and aarch64, ucontext elsewhere (or with GXR_UCONTEXT). */
#if (defined(__x86_64__) || defined(__aarch64__)) && !defined(GXR_UCONTEXT)
#define GXR_SWITCH_ASM 1
#else
#define GXR_SWITCH_ASM 0
#endif
#if defined(__SANITIZE_ADDRESS__)
#define GXR_ASAN 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
#define GXR_ASAN 1
#endif
#endif
#ifndef GXR_ASAN
#define GXR_ASAN 0
#endif
#if GXR_ASAN
void __sanitizer_start_switch_fiber(void **fake_stack_save, const void *bottom, size_t size);
void __sanitizer_finish_switch_fiber(void *fake_stack_save, const void **bottom_old, size_t *size_old);
void __asan_unpoison_memory_region(void const volatile *addr, size_t size);
#endif
#if !defined(MAP_ANONYMOUS) && defined(MAP_ANON)
#define MAP_ANONYMOUS MAP_ANON
#endif
#ifndef GXR_STACK_SIZE
#define GXR_STACK_SIZE ((size_t)256 * 1024)
#endif
#define GXR_STACK ((size_t)GXR_STACK_SIZE) /* a task's: 256 KB, or #taskstack */
#define GXR_GUARD ((size_t)64 * 1024)
/* A taskgroup: its live tasks, who waits for them, the group the opening
 * task was inside (up: cancelling a group cancels every group below it,
 * and the body of each, which their openers run), whether it is cancelled
 * (left early, or a task failed), and for one whose tasks may fail (spawned
 * ! functions): where the first error goes (err, a gxs_Error the emitter
 * declared), copied into the arena current where the group opened. */
struct gxr_group {
	size_t live;
	struct gxr_task *waiter;
	struct gxr_group *up;
	int cancelled, failed;
	void *err;
	struct gxr_arena *arena;
	struct gxr_group *prev; /* the opener's innermost group before this one */
	int64_t grace;          /* taskgroup(_, grace): ms its tasks outlast a cancellation from outside */
	uint64_t grace_at;      /* when that grace ends (0: no cancellation from outside yet) */
	uint64_t timeout_at;    /* taskgroup(timeout, _): when it times out (0: never) */
	int timedout;           /* it has: cancelled as from outside (its grace applies) */
};
/* a task waiting in a queue, in order (channels); a select waits in several
 * at once, through a node per channel, which lives in the waiting frame */
struct gxr_wnode {
	struct gxr_task *t;
	struct gxr_wnode *next;
	struct gxr_waitq *q; /* the queue it is in (NULL: out of it) */
};
struct gxr_waitq { struct gxr_wnode *head, *tail; };
/* what a blocked task waits in, so cancellation can take it out */
enum { GXR_W_NONE, GXR_W_TIMER, GXR_W_READ, GXR_W_WRITE, GXR_W_QUEUE };
struct gxr_task {
	void *sp;                /* switched out: its stack pointer */
#if !GXR_SWITCH_ASM
	ucontext_t uc;
#endif
	struct gxr_task *next;   /* in the run queue, the dead or the spare list */
	struct gxr_arena *cur;   /* switched out: its current arena */
#ifdef GXR_PROV
	struct gxr_prov_local *prov; /* gxc -P, switched out: its locals whose address is taken */
	struct gxr_prov_out pout;    /* gxc -P: its arena's link to the group's */
	const struct gxr_prov_out *outs; /* gxc -P, switched out: the chain (main: NULL) */
#endif
	struct gxr_arena arena;  /* what it allocates outside pools: freed when it ends */
	struct gxr_group *group;  /* the group it was spawned in (NULL: the thread's main) */
	struct gxr_group *inner;  /* the innermost group it opened and is inside (its body) */
	int waiting;             /* GXR_W_*: blocked where (not a group's end: that is a join) */
	void *wobj;              /* GXR_W_READ/WRITE: the descriptor's state */
	uint64_t tseq;           /* GXR_W_TIMER: its timer's sequence number (others are stale) */
	size_t didx;             /* a wait's deadline (the _for calls): its timer's place in the heap + 1 (0: none) */
	int timedout;            /* that deadline passed while it waited */
	struct gxr_task *anext, *aprev; /* every live task of this thread (gxr_all) */
	void (*run)(void *);
	void *args;              /* run's argument: a copy at the top of the stack */
	char *stack;             /* the mapping; NULL for the main task */
	const void *sbottom;     /* the usable stack, for AddressSanitizer */
	size_t ssize;
	void *fake;
	int nowait;              /* GXR_CHECK_NOWAIT: nowait functions and blocks it is inside */
	int line;                /* the line it was spawned at (0: the thread's main), for a panic's message */
};
#if GXR_SWITCH_ASM
void gxr_switch(void **from_sp, void *to_sp);
#ifdef __APPLE__
#define GXR_SYM(name) "_" #name
#else
#define GXR_SYM(name) #name
#endif
#if defined(__x86_64__)
/* the .byte pairs are stmxcsr (%rsp) and ldmxcsr (%rsp): tcc 0.9.27 has neither */
__asm__(".text\n"
        ".globl " GXR_SYM(gxr_switch) "\n"
        GXR_SYM(gxr_switch) ":\n"
        "\tpushq %rbp\n\tpushq %rbx\n\tpushq %r12\n\tpushq %r13\n\tpushq %r14\n\tpushq %r15\n"
        "\tsubq $8, %rsp\n\t.byte 0x0f, 0xae, 0x1c, 0x24\n\tfnstcw 4(%rsp)\n"
        "\tmovq %rsp, (%rdi)\n"
        "\tmovq %rsi, %rsp\n"
        "\t.byte 0x0f, 0xae, 0x14, 0x24\n\tfldcw 4(%rsp)\n\taddq $8, %rsp\n"
        "\tpopq %r15\n\tpopq %r14\n\tpopq %r13\n\tpopq %r12\n\tpopq %rbx\n\tpopq %rbp\n"
        "\tret\n");
/* a new stack that "returns" into entry: 16-byte aligned as after a call */
static void *gxr_stack_init(char *top, void (*entry)(void))
{
	uint64_t *sp = (uint64_t *)top;
	*--sp = 0;
	*--sp = (uint64_t)(uintptr_t)entry;
	sp -= 6;                          /* rbp rbx r12 r13 r14 r15 */
	memset(sp, 0, 6 * sizeof *sp);
	*--sp = UINT64_C(0x0000037F00001F80); /* MXCSR, then the x87 control word */
	return sp;
}
#else
__asm__(".text\n"
        ".globl " GXR_SYM(gxr_switch) "\n"
        ".p2align 2\n"
        GXR_SYM(gxr_switch) ":\n"
        "\tsub sp, sp, #160\n"
        "\tstp x19, x20, [sp, #0]\n\tstp x21, x22, [sp, #16]\n\tstp x23, x24, [sp, #32]\n"
        "\tstp x25, x26, [sp, #48]\n\tstp x27, x28, [sp, #64]\n\tstp x29, x30, [sp, #80]\n"
        "\tstp d8, d9, [sp, #96]\n\tstp d10, d11, [sp, #112]\n\tstp d12, d13, [sp, #128]\n"
        "\tstp d14, d15, [sp, #144]\n"
        "\tmov x2, sp\n\tstr x2, [x0]\n\tmov sp, x1\n"
        "\tldp x19, x20, [sp, #0]\n\tldp x21, x22, [sp, #16]\n\tldp x23, x24, [sp, #32]\n"
        "\tldp x25, x26, [sp, #48]\n\tldp x27, x28, [sp, #64]\n\tldp x29, x30, [sp, #80]\n"
        "\tldp d8, d9, [sp, #96]\n\tldp d10, d11, [sp, #112]\n\tldp d12, d13, [sp, #128]\n"
        "\tldp d14, d15, [sp, #144]\n"
        "\tadd sp, sp, #160\n"
        "\tret\n");
static void *gxr_stack_init(char *top, void (*entry)(void))
{
	uint64_t *sp = (uint64_t *)top - 20;
	memset(sp, 0, 20 * sizeof *sp);
	sp[11] = (uint64_t)(uintptr_t)entry; /* x30: where ret goes */
	return sp;
}
#endif
#endif
static GXR_TLS struct gxr_task gxr_main_task;
static GXR_TLS struct gxr_task *gxr_self_;
/* the running task; a thread starts as its main task */
static inline struct gxr_task **gxr_selfp(void)
{
	if (!gxr_self_)
		gxr_self_ = &gxr_main_task;
	return &gxr_self_;
}
#define gxr_self (*gxr_selfp())
static int gxr_cur_line(void)
{
	return gxr_self->line;
}
/* nowait's backstop, compiled in with -DGXR_CHECK_NOWAIT (gx -g,
 * make check-sched): gxc proved a nowait function or block never reaches
 * the scheduler; reaching it there is a gxc bug, and a panic */
#if GXR_CHECK_NOWAIT
#define gxr_nowait_enter() ((void)gxr_self->nowait++)
#define gxr_nowait_leave() ((void)gxr_self->nowait--)
#else
#define gxr_nowait_enter() ((void)0)
#define gxr_nowait_leave() ((void)0)
#endif
static GXR_TLS struct gxr_task *gxr_prev;    /* the task that switched to the running one */
static GXR_TLS struct gxr_task *gxr_runq;
static GXR_TLS struct gxr_task *gxr_runq_tail;
static GXR_TLS struct gxr_task *gxr_dead;    /* ended; their stacks are free once switched away from */
static GXR_TLS struct gxr_task *gxr_spare;   /* stacks to reuse */
static GXR_TLS int gxr_nspare;
struct gxr_timer { uint64_t at, seq; struct gxr_task *t; int dl; }; /* dl: a wait's deadline */
/* this thread's live tasks, for cancelling (a function's static: tidy drops
 * unused functions, and a variable only they named would be left behind) */
static inline struct gxr_task **gxr_allp(void)
{
	static GXR_TLS struct gxr_task *all;
	return &all;
}
#define gxr_all (*gxr_allp())
static GXR_TLS struct gxr_timer *gxr_timers; /* a binary heap, earliest first */
static GXR_TLS size_t gxr_ntimers;
static GXR_TLS size_t gxr_ctimers;
static GXR_TLS uint64_t gxr_timer_seq;
static uint64_t gxr_now(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000000000u + (uint64_t)ts.tv_nsec;
}
/* GX_SCHED_SEED=n (testing, tests/sched.sh): the scheduler runs a random
 * ready task instead of the first, and a task yields at random after a
 * channel send, a receive and a spawn; the same n gives the same order (in
 * each thread). A program must not depend on FIFO order for its result. */
static GXR_TLS uint64_t gxr_sched_rng;
static int gxr_sched_random(void)
{
	static GXR_TLS int on = -1;
	if (on < 0) {
		const char *v = getenv("GX_SCHED_SEED");
		on = v && *v;
		gxr_sched_rng = on ? strtoull(v, NULL, 10) * UINT64_C(0x9e3779b97f4a7c15) | 1 : 1;
	}
	return on;
}
static uint64_t gxr_sched_next(void) /* xorshift64 */
{
	gxr_sched_rng ^= gxr_sched_rng << 13;
	gxr_sched_rng ^= gxr_sched_rng >> 7;
	gxr_sched_rng ^= gxr_sched_rng << 17;
	return gxr_sched_rng;
}
static void gxr_ready(struct gxr_task *t)
{
	t->next = NULL;
	if (gxr_runq_tail)
		gxr_runq_tail->next = t;
	else
		gxr_runq = t;
	gxr_runq_tail = t;
}
static int gxr_timer_less(const struct gxr_timer *a, const struct gxr_timer *b)
{
	return a->at != b->at ? a->at < b->at : a->seq < b->seq;
}
/* x at place i of the heap (a deadline's task knows where, to remove it) */
static void gxr_timer_put(size_t i, struct gxr_timer x)
{
	gxr_timers[i] = x;
	if (x.dl)
		x.t->didx = i + 1;
}
static void gxr_timer_up(size_t i)
{
	struct gxr_timer x = gxr_timers[i];
	while (i && gxr_timer_less(&x, &gxr_timers[(i - 1) / 2])) {
		gxr_timer_put(i, gxr_timers[(i - 1) / 2]);
		i = (i - 1) / 2;
	}
	gxr_timer_put(i, x);
}
static void gxr_timer_down(size_t i)
{
	struct gxr_timer x = gxr_timers[i];
	for (;;) {
		size_t l = 2 * i + 1, m = l;
		if (l >= gxr_ntimers)
			break;
		if (l + 1 < gxr_ntimers && gxr_timer_less(&gxr_timers[l + 1], &gxr_timers[l]))
			m = l + 1;
		if (!gxr_timer_less(&gxr_timers[m], &x))
			break;
		gxr_timer_put(i, gxr_timers[m]);
		i = m;
	}
	gxr_timer_put(i, x);
}
/* the timer at place i out of the heap */
static struct gxr_timer gxr_timer_take(size_t i)
{
	struct gxr_timer t = gxr_timers[i];
	if (t.dl)
		t.t->didx = 0;
	if (i < --gxr_ntimers) {
		gxr_timer_put(i, gxr_timers[gxr_ntimers]);
		gxr_timer_down(i);
		gxr_timer_up(i);
	}
	return t;
}
static void gxr_timer_push(uint64_t at, struct gxr_task *t, int dl, int line)
{
	struct gxr_timer x;
	if (gxr_ntimers == gxr_ctimers) {
		gxr_ctimers = gxr_ctimers ? gxr_ctimers * 2 : 64;
		gxr_timers = realloc(gxr_timers, gxr_ctimers * sizeof *gxr_timers);
		if (!gxr_timers)
			gxr_panic(line, "out of memory");
	}
	x.at = at;
	x.seq = gxr_timer_seq++;
	x.t = t;
	x.dl = dl;
	if (!dl) {
		t->waiting = GXR_W_TIMER;
		t->tseq = x.seq;
	}
	gxr_timers[gxr_ntimers++] = x;
	gxr_timer_up(gxr_ntimers - 1);
}
static void gxr_timer_add(uint64_t at, struct gxr_task *t, int line)
{
	gxr_timer_push(at, t, 0, line);
}
/* the running task's next wait ends by ms milliseconds from now (a _for
 * call; ms <= 0: at once, unless it needn't wait); gxr_deadline_end after */
static void gxr_deadline(int64_t ms, int line)
{
	gxr_self->timedout = 0;
	gxr_timer_push(gxr_now() + (ms > 0 ? (uint64_t)ms * 1000000u : 0), gxr_self, 1, line);
}
/* the wait is over: its deadline goes; 1 when it passed */
static int gxr_deadline_end(void)
{
	int late = gxr_self->timedout;
	if (gxr_self->didx)
		gxr_timer_take(gxr_self->didx - 1);
	gxr_self->timedout = 0;
	return late;
}
/* the tasks whose time has come join the run queue */
static void gxr_grace_fire(void);
static uint64_t gxr_grace_next(void);
static int gxr_sigwatch(void);
static int gxr_sigpipe(void);
static void gxr_sigpipe_drain(int fd);
static inline int *gxr_sigwatched(void);
static int gxr_sig_unseen(void);
static void gxr_unblock(struct gxr_task *t);
static void gxr_timers_fire(void)
{
	uint64_t now;
	gxr_grace_fire();
	if (!gxr_ntimers)
		return;
	now = gxr_now();
	while (gxr_ntimers && gxr_timers[0].at <= now) {
		struct gxr_timer x = gxr_timer_take(0);
		if (x.dl) { /* a wait's deadline: out of what it waits in */
			if (x.t->waiting != GXR_W_NONE) {
				x.t->timedout = 1;
				gxr_unblock(x.t);
			}
		} else if (x.t->waiting == GXR_W_TIMER && x.t->tseq == x.seq) { /* else cancelled: stale */
			x.t->waiting = GXR_W_NONE;
			gxr_ready(x.t);
		}
	}
}
/* the stacks of ended tasks, now that nothing runs on them */
static void gxr_reap(void)
{
	while (gxr_dead) {
		struct gxr_task *t = gxr_dead;
		gxr_dead = t->next;
		if (gxr_nspare < 64) {
			t->next = gxr_spare;
			gxr_spare = t;
			gxr_nspare++;
		} else {
			munmap(t->stack, GXR_STACK);
		}
	}
}
static void gxr_fiber_done(void)
{
#if GXR_ASAN
	const void *bottom;
	size_t size;
	__sanitizer_finish_switch_fiber(gxr_self->fake, &bottom, &size);
	if (gxr_prev == &gxr_main_task && !gxr_main_task.sbottom) {
		gxr_main_task.sbottom = bottom;
		gxr_main_task.ssize = size;
	}
#endif
}
/* run t, until something switches back to the running task */
static void gxr_switch_to(struct gxr_task *t)
{
	struct gxr_task *self = gxr_self;
	if (t == self)
		return;
	self->cur = gxr_cur;
	gxr_prev = self;
	gxr_self = t;
	gxr_cur = t->cur;
#ifdef GXR_PROV
	self->prov = *gxr_prov_locals();
	*gxr_prov_locals() = t->prov;
	self->outs = *gxr_prov_outs();
	*gxr_prov_outs() = t->outs;
#endif
#if GXR_ASAN
	__sanitizer_start_switch_fiber(self->run && !self->group ? NULL : &self->fake, t->sbottom, t->ssize);
#endif
#if GXR_SWITCH_ASM
	gxr_switch(&self->sp, t->sp);
#else
	swapcontext(&self->uc, &t->uc);
#endif
	gxr_fiber_done();
	gxr_reap();
}
/* ---- file descriptors ----
 * Tasks wait for a descriptor to be readable or writable (wait_read,
 * wait_write); the scheduler asks the kernel (epoll on Linux, else poll)
 * when nothing else can run, and now and then when something can. Output
 * goes through a buffer per descriptor (gxr_fd_send): writes from several
 * tasks never interleave, and a writer waits only when the buffer is full.
 * The scheduler writes the buffers out before it waits and every 64
 * switches, so what several tasks write to one descriptor meanwhile goes in
 * one system call (the busier, the more); what the descriptor doesn't take
 * waits until it is writable. gen counts
 * the descriptor's closes: a stale copy of a closed descriptor (whose
 * number the kernel may give a new one) is told apart by it. */
#define GXR_IN 1u
#define GXR_OUT 2u
#define GXR_OUTMAX ((size_t)1 << 20)
#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif
struct gxr_fdstate {
	struct gxr_task *readers, *writers; /* waiting, linked through next */
	char *out;                          /* accepted, not yet written: [off, len) */
	size_t off, len, cap;
	int err;                            /* a buffered write failed: its errno */
	int dirty;                          /* in gxr_dirty: to write out this round */
	int outwait;                        /* waiting to be writable for the rest (counted in gxr_pending) */
	unsigned armed;                     /* the events asked of the kernel */
	int file;                           /* not pollable (a regular file): always ready */
	int timedout;                       /* a read or write (the library's) waited too long */
	int64_t rms, wms;                   /* those limits, ms (0: none): lib/net's c.timeouts */
	uint64_t gen;
};
/* by descriptor, an entry made on first use and freed by gxr_fd_close: an
 * entry never moves (waiting tasks point at it), and each thread's memory
 * follows the descriptors it has open, not the process's highest number */
static GXR_TLS struct gxr_fdstate **gxr_fds;
static GXR_TLS size_t gxr_nfds;
static GXR_TLS uint64_t gxr_fdgen;              /* generations given out (never 0) */
static GXR_TLS size_t gxr_pending;             /* waiting tasks and outwait buffers */
static GXR_TLS int *gxr_dirty;                  /* descriptors with output to write this round */
static GXR_TLS size_t gxr_ndirty;
static GXR_TLS size_t gxr_cdirty;
static GXR_TLS unsigned gxr_tick;
#if GXR_EPOLL
static GXR_TLS int gxr_epfd = -1;
#endif
static void gxr_schedule(int line);
static struct gxr_fdstate *gxr_fd(int fd, int line)
{
	if (fd < 0)
		gxr_panic(line, "a negative file descriptor");
	if ((size_t)fd >= gxr_nfds) {
		size_t n = gxr_nfds ? gxr_nfds : 64;
		while (n <= (size_t)fd)
			n *= 2;
		gxr_fds = realloc(gxr_fds, n * sizeof *gxr_fds);
		if (!gxr_fds)
			gxr_panic(line, "out of memory");
		memset(gxr_fds + gxr_nfds, 0, (n - gxr_nfds) * sizeof *gxr_fds);
		gxr_nfds = n;
	}
	if (!gxr_fds[fd]) {
		if (!(gxr_fds[fd] = calloc(1, sizeof **gxr_fds)))
			gxr_panic(line, "out of memory");
		gxr_fds[fd]->gen = ++gxr_fdgen;
	}
	return gxr_fds[fd];
}
/* fd's entry, or NULL if it has none */
static struct gxr_fdstate *gxr_fd_find(int fd)
{
	return fd >= 0 && (size_t)fd < gxr_nfds ? gxr_fds[fd] : NULL;
}
static uint64_t gxr_fd_gen(int fd)
{
	struct gxr_fdstate *s = gxr_fd_find(fd);
	return s ? s->gen : 0;
}
static void gxr_fd_wake(struct gxr_task **l)
{
	while (*l) {
		struct gxr_task *t = *l;
		*l = t->next;
		gxr_pending--;
		t->waiting = GXR_W_NONE;
		gxr_ready(t);
	}
}
/* ask the kernel for what the waiters and the buffer need */
static void gxr_fd_arm(int fd, struct gxr_fdstate *s)
{
	unsigned want = (s->readers ? GXR_IN : 0) | (s->writers || s->outwait ? GXR_OUT : 0);
	if (s->file) {
		gxr_fd_wake(&s->readers);
		gxr_fd_wake(&s->writers);
		return;
	}
#if GXR_EPOLL
	if (want != s->armed) {
		struct epoll_event ev;
		memset(&ev, 0, sizeof ev);
		ev.events = (want & GXR_IN ? EPOLLIN : 0) | (want & GXR_OUT ? EPOLLOUT : 0);
		ev.data.fd = fd;
		if (gxr_epfd < 0 && (gxr_epfd = epoll_create1(EPOLL_CLOEXEC)) < 0)
			gxr_panic(0, "epoll_create1 failed");
		if (epoll_ctl(gxr_epfd, !s->armed ? EPOLL_CTL_ADD : want ? EPOLL_CTL_MOD : EPOLL_CTL_DEL, fd, &ev) != 0 &&
		    errno == EPERM) { /* a regular file: epoll can't wait for it, and needn't */
			s->file = 1;
			gxr_fd_wake(&s->readers);
			gxr_fd_wake(&s->writers);
			return;
		}
	}
#else
	(void)fd;
#endif
	s->armed = want;
}
static int gxr_cancelled(void);
/* the running task waits until fd is readable (or writable), for at most
 * ms milliseconds (< 0: no limit): 0, 1 when the task is cancelled (before
 * or while it waits), 2 when the time ran out */
static int gxr_fd_wait(int fd, int write, int64_t ms, int line)
{
	struct gxr_fdstate *s = gxr_fd(fd, line);
	struct gxr_task **l = write ? &s->writers : &s->readers;
	int late;
	if (gxr_cancelled())
		return 1;
	if (ms >= 0)
		gxr_deadline(ms, line);
	gxr_self->next = *l;
	*l = gxr_self;
	gxr_self->waiting = write ? GXR_W_WRITE : GXR_W_READ;
	gxr_self->wobj = s;
	gxr_pending++;
	gxr_fd_arm(fd, s); /* a file is ready at once: then this is a yield */
	gxr_schedule(line);
	late = ms >= 0 && gxr_deadline_end();
	return gxr_cancelled() ? 1 : late ? 2 : 0;
}
static long gxr_fd_write(int fd, const char *p, size_t n)
{
	long k = (long)send(fd, p, n, MSG_NOSIGNAL);
	if (k < 0 && errno == ENOTSOCK)
		k = (long)write(fd, p, n);
	return k;
}
/* write what is buffered, as far as the descriptor takes it; the rest
 * waits until it is writable */
static void gxr_fd_flush(struct gxr_fdstate *s, int fd)
{
	while (s->off < s->len) {
		long k = gxr_fd_write(fd, s->out + s->off, s->len - s->off);
		if (k < 0) {
			if (errno == EINTR)
				continue;
			if (errno == EAGAIN || errno == EWOULDBLOCK)
				break;
			s->err = errno;
			s->off = s->len;
			break;
		}
		s->off += (size_t)k;
	}
	if (s->off == s->len) { /* all out: no buffer while idle */
		free(s->out);
		s->out = NULL;
		s->off = s->len = s->cap = 0;
		if (s->outwait) {
			s->outwait = 0;
			gxr_pending--;
		}
	} else if (!s->outwait) {
		s->outwait = 1;
		gxr_pending++;
	}
	gxr_fd_arm(fd, s);
}
/* the round's output */
static void gxr_flush_dirty(void)
{
	size_t i;
	for (i = 0; i < gxr_ndirty; i++) {
		struct gxr_fdstate *s = gxr_fd_find(gxr_dirty[i]);
		if (s && s->dirty) { /* NULL: closed since */
			s->dirty = 0;
			if (!s->outwait)
				gxr_fd_flush(s, gxr_dirty[i]);
		}
	}
	gxr_ndirty = 0;
}
static void gxr_poll(int ms);
/* the running task waits: run the others until it is ready again */
static void gxr_schedule(int line)
{
#if GXR_CHECK_NOWAIT
	if (gxr_self->nowait)
		gxr_panic(line, "nowait: a task switch inside a nowait function or block (a gxc bug: it was checked "
		          "not to wait)");
#endif
	for (;;) {
		struct gxr_task *t;
		gxr_timers_fire();
		if (gxr_runq && (++gxr_tick & 63) == 0) {
			if (gxr_ndirty)
				gxr_flush_dirty();
			if (gxr_pending)
				gxr_poll(0);
		}
		if ((t = gxr_runq)) {
			if (t->next && gxr_sched_random()) { /* GX_SCHED_SEED: any ready task */
				struct gxr_task *p = NULL, *q;
				size_t n = 0, k;
				for (q = gxr_runq; q; q = q->next)
					n++;
				k = (size_t)(gxr_sched_next() % n);
				for (t = gxr_runq; k--; t = t->next)
					p = t;
				if (p)
					p->next = t->next;
				else
					gxr_runq = t->next;
				if (gxr_runq_tail == t)
					gxr_runq_tail = p;
				gxr_switch_to(t);
				return;
			}
			gxr_runq = t->next;
			if (!gxr_runq)
				gxr_runq_tail = NULL;
			gxr_switch_to(t);
			return;
		}
		if (gxr_ndirty) {
			gxr_flush_dirty();
			continue;
		}
		if (!gxr_ntimers && !gxr_pending && !gxr_grace_next()) {
			gxr_task_line = NULL; /* every task is to blame, not the one the scheduler found last */
			gxr_panic(line, "every task is waiting: deadlock");
		}
		{
			uint64_t now = gxr_now(), at = gxr_ntimers ? gxr_timers[0].at : 0, g = gxr_grace_next(), ns;
			int sig = gxr_sigwatch(); /* first: a signal must wake this thread whatever it waits for */
			if (sig >= 0 && gxr_sig_unseen())
				continue; /* came before the pipe was there to be written to: see it now */
			if (g && (!at || g < at)) /* a grace ending is a deadline too */
				at = g;
			ns = at > now ? at - now : 0;
			if (gxr_pending || sig >= 0) {
				gxr_poll(!at ? -1 : (int)((ns + 999999u) / 1000000u));
			} else if (ns) {
				struct timespec ts;
				ts.tv_sec = (time_t)(ns / 1000000000u);
				ts.tv_nsec = (long)(ns % 1000000000u);
				nanosleep(&ts, NULL);
			}
		}
	}
}
/* #signals cancel: this thread's signal pipe, in its poller (-1: signals
 * aren't caught, or no pipe) */
static inline int *gxr_sigwatched(void)
{
	static GXR_TLS int fd; /* + 1 */
	return &fd;
}
static int gxr_sigwatch(void)
{
#if GXR_SIGNALS
	int *w = gxr_sigwatched(), fd;
	if (*w)
		return *w - 1;
	if ((fd = gxr_sigpipe()) < 0)
		return -1;
#if GXR_EPOLL
	{
		struct epoll_event ev;
		memset(&ev, 0, sizeof ev);
		ev.events = EPOLLIN;
		ev.data.fd = fd;
		if (gxr_epfd < 0 && (gxr_epfd = epoll_create1(EPOLL_CLOEXEC)) < 0)
			gxr_panic(0, "epoll_create1 failed");
		if (epoll_ctl(gxr_epfd, EPOLL_CTL_ADD, fd, &ev) != 0)
			return -1;
	}
#endif
	*w = fd + 1;
	return fd;
#else
	return -1;
#endif
}
/* what the kernel reports ready: wake its waiters, write its buffer */
static void gxr_fd_ready(int fd, unsigned ev)
{
	struct gxr_fdstate *s = gxr_fd_find(fd);
	if (!s)
		return;
	if (ev & GXR_IN)
		gxr_fd_wake(&s->readers);
	if (ev & GXR_OUT) {
		if (s->outwait)
			gxr_fd_flush(s, fd);
		if (!s->outwait)
			gxr_fd_wake(&s->writers);
	}
	gxr_fd_arm(fd, s);
}
#if GXR_EPOLL
/* the events of one wait: the thread's, not a local, which would put 3 kB on
 * the stack of whichever task runs the scheduler (and make each task's touched
 * stack two pages, not one) */
static GXR_TLS struct epoll_event gxr_evs[256];
static void gxr_poll(int ms)
{
	struct epoll_event *const ev = gxr_evs;
	int n, i;
	if (gxr_epfd < 0)
		return;
	n = epoll_wait(gxr_epfd, ev, 256, ms);
	for (i = 0; i < n; i++) {
		unsigned e = ev[i].events, x = e & (EPOLLERR | EPOLLHUP) ? GXR_IN | GXR_OUT : 0;
		if (*gxr_sigwatched() && ev[i].data.fd == *gxr_sigwatched() - 1) { /* a signal: seen next round */
			gxr_sigpipe_drain(ev[i].data.fd);
			continue;
		}
		gxr_fd_ready(ev[i].data.fd, x | (e & EPOLLIN ? GXR_IN : 0) | (e & EPOLLOUT ? GXR_OUT : 0));
	}
}
#else
static GXR_TLS struct pollfd *gxr_pollfds;
static GXR_TLS size_t gxr_cpollfds;
static void gxr_poll(int ms)
{
	struct pollfd *p = gxr_pollfds;
	size_t cap = gxr_cpollfds, n = 0, i;
	for (i = 0; i < gxr_nfds; i++)
		if (gxr_fds[i] && gxr_fds[i]->armed) {
			if (n == cap) {
				cap = cap ? cap * 2 : 64;
				p = realloc(p, cap * sizeof *p);
				if (!p)
					gxr_panic(0, "out of memory");
				gxr_pollfds = p;
				gxr_cpollfds = cap;
			}
			p[n].fd = (int)i;
			p[n].events = (short)((gxr_fds[i]->armed & GXR_IN ? POLLIN : 0) | (gxr_fds[i]->armed & GXR_OUT ? POLLOUT : 0));
			p[n++].revents = 0;
		}
	if (*gxr_sigwatched()) { /* the signal pipe, last */
		if (n == cap) {
			cap = cap ? cap * 2 : 64;
			if (!(p = realloc(p, cap * sizeof *p)))
				gxr_panic(0, "out of memory");
			gxr_pollfds = p;
			gxr_cpollfds = cap;
		}
		p[n].fd = *gxr_sigwatched() - 1;
		p[n].events = POLLIN;
		p[n++].revents = 0;
	}
	if (poll(p, (nfds_t)n, ms) <= 0)
		return;
	for (i = 0; i < n; i++)
		if (p[i].revents && *gxr_sigwatched() && p[i].fd == *gxr_sigwatched() - 1)
			gxr_sigpipe_drain(p[i].fd);
		else if (p[i].revents) {
			short r = p[i].revents;
			unsigned x = r & (POLLERR | POLLHUP | POLLNVAL) ? GXR_IN | GXR_OUT : 0;
			gxr_fd_ready(p[i].fd, x | (r & POLLIN ? GXR_IN : 0) | (r & POLLOUT ? GXR_OUT : 0));
		}
}
#endif
/* n bytes to fd, after what it has buffered: 0, or -errno (a failure,
 * perhaps of an earlier write). Written this round; waits only while the
 * buffer is full. */
static int gxr_fd_send(int fd, const char *p, size_t n, int line)
{
	struct gxr_fdstate *s = gxr_fd(fd, line);
	const uint64_t gen = s->gen;
	if (s->err)
		return -s->err;
	if (!n)
		return 0;
	if (s->off && s->len + n > s->cap) { /* reuse the written part */
		memmove(s->out, s->out + s->off, s->len - s->off);
		s->len -= s->off;
		s->off = 0;
	}
	if (s->len + n > s->cap) {
		size_t cap = s->cap ? s->cap : 1024;
		while (cap < s->len + n)
			cap *= 2;
		if (!(s->out = realloc(s->out, cap)))
			gxr_panic(line, "out of memory");
		s->cap = cap;
	}
	memcpy(s->out + s->len, p, n);
	s->len += n;
	if (!s->dirty && !s->outwait) {
		if (gxr_ndirty == gxr_cdirty) {
			gxr_cdirty = gxr_cdirty ? gxr_cdirty * 2 : 64;
			if (!(gxr_dirty = realloc(gxr_dirty, gxr_cdirty * sizeof *gxr_dirty)))
				gxr_panic(line, "out of memory");
		}
		gxr_dirty[gxr_ndirty++] = fd;
		s->dirty = 1;
	}
	while (s->len - s->off > GXR_OUTMAX && !s->err) {
		int r = 0;
		if (!s->outwait) {
			s->dirty = 0;
			gxr_fd_flush(s, fd);
		}
		if (s->outwait)
			r = gxr_fd_wait(fd, 1, s->wms > 0 ? s->wms : -1, line);
		if (gxr_fd_gen(fd) != gen)
			return -EBADF; /* another task closed it meanwhile: s is gone */
		if (r == 1)
			return -ECANCELED; /* what is buffered stays, for close */
		if (r == 2) { /* the peer doesn't read: what is buffered is dropped by close */
			s->timedout = 1;
			s->err = ETIMEDOUT;
		}
	}
	return s->err ? -s->err : 0;
}
/* a new descriptor (accepted, connected, opened): its generation */
static uint64_t gxr_fd_open(int fd, int line)
{
	struct gxr_fdstate *s = gxr_fd(fd, line);
	s->err = 0;
	s->file = 0;
	s->timedout = 0;
	s->rms = s->wms = 0;
	return s->gen = ++gxr_fdgen;
}
/* lib/net's c.timeouts: the longest a read (or a write, close's too) waits */
static void gxr_fd_timeouts(int fd, int64_t rms, int64_t wms)
{
	struct gxr_fdstate *s = gxr_fd(fd, 0);
	s->rms = rms;
	s->wms = wms;
}
static int64_t gxr_fd_rtimeout(int fd)
{
	return gxr_fd(fd, 0)->rms;
}
static int64_t gxr_fd_wtimeout(int fd)
{
	return gxr_fd(fd, 0)->wms;
}
/* lib/net's d.timeouts on a datagram socket: a read that timed out may be tried again */
static void gxr_fd_rearm(int fd)
{
	gxr_fd(fd, 0)->timedout = 0;
}
/* t: it timed out now (a read); returns whether a read or write has */
static int gxr_fd_timedout(int fd, int t)
{
	struct gxr_fdstate *s = gxr_fd(fd, 0);
	if (t)
		s->timedout = 1;
	return s->timedout;
}
/* writes what is buffered, then closes: 0 or -errno */
static int gxr_fd_close(int fd, int line)
{
	struct gxr_fdstate *s = gxr_fd(fd, line);
	const uint64_t gen = s->gen;
	if (s->dirty) {
		s->dirty = 0;
		gxr_fd_flush(s, fd);
	}
	while (s->outwait && !s->err) {
		int r = gxr_fd_wait(fd, 1, s->wms > 0 ? s->wms : -1, line);
		if (gxr_fd_gen(fd) != gen)
			return -EBADF; /* another task closed it meanwhile: not ours to close */
		if (r)
			break; /* cancelled, or the write timeout: what is left is dropped */
	}
	if (s->outwait) {
		s->outwait = 0;
		gxr_pending--;
	}
	free(s->out);
	gxr_fd_wake(&s->readers); /* they find the descriptor gone */
	gxr_fd_wake(&s->writers);
	gxr_fd_arm(fd, s);
	free(s);
	gxr_fds[fd] = NULL;
	return close(fd) == 0 ? 0 : -errno;
}
static void gxr_yield(int line)
{
	gxr_timers_fire();
	if (!gxr_runq)
		return;
	gxr_ready(gxr_self);
	gxr_schedule(line);
}
/* GX_SCHED_SEED: where a task could have waited, it may let others run */
static void gxr_sched_point(int line)
{
#if GXR_CHECK_NOWAIT
	if (gxr_self->nowait) /* no switch where gxc says none is: a random one here would trip the backstop */
		return;
#endif
	if (gxr_sched_random() && gxr_runq && gxr_sched_next() % 4 == 0)
		gxr_yield(line);
}
/* is the running task cancelled: its group, or one it is nested in? (main,
 * in no group, isn't) */
/* ---- signals (#signals cancel, the default) ----
 * The first SIGINT or SIGTERM while a taskgroup is open cancels every
 * root taskgroup on every thread; a second one, or one while none is open,
 * has the system's action. The handler only sets got and writes a byte to
 * each scheduler's pipe (async-signal-safe), so a thread waiting in the
 * kernel wakes; pipes stay open for the process's life (a closed one's
 * number could be reused) and pass to the next thread that needs one. */
#if GXR_THREADS
#define GXR_LOAD(x) __atomic_load_n(&(x), __ATOMIC_ACQUIRE)
#define GXR_STORE(x, v) __atomic_store_n(&(x), (v), __ATOMIC_RELEASE)
#define GXR_ADD(x, n) __atomic_add_fetch(&(x), (n), __ATOMIC_ACQ_REL)
#define GXR_CAS(x, a, b) __atomic_compare_exchange_n(&(x), &(a), (b), 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)
#else
#define GXR_LOAD(x) (x)
#define GXR_STORE(x, v) ((x) = (v))
#define GXR_ADD(x, n) ((x) += (n))
#define GXR_CAS(x, a, b) ((x) == (a) ? ((x) = (b), 1) : ((a) = (x), 0))
#endif
enum { GXR_SIGFDS = 1024 };
struct gxr_sigstate {
	volatile sig_atomic_t got; /* the signal that came (0: none) */
	int groups;                /* open taskgroups, all threads */
	int wfd[GXR_SIGFDS];       /* a scheduler's pipe: the write end + 1 */
	int rfd[GXR_SIGFDS];       /* and its read end */
	int busy[GXR_SIGFDS];      /* a thread has it */
	int n;
};
static struct gxr_sigstate *gxr_sig(void) /* a function's static: tidy (see gxr_allp) */
{
	static struct gxr_sigstate s;
	return &s;
}
/* this thread's pipe slot + 1 (0: none yet), and whether it has seen the signal */
static inline int *gxr_sigslot(void)
{
	static GXR_TLS int slot;
	return &slot;
}
static inline int *gxr_sigseen(void)
{
	static GXR_TLS int seen;
	return &seen;
}
/* a signal came that this thread hasn't acted on yet */
static int gxr_sig_unseen(void)
{
	return GXR_LOAD(gxr_sig()->got) && !*gxr_sigseen();
}
static void gxr_on_signal(int sig)
{
	struct gxr_sigstate *s = gxr_sig();
	int e = errno, i, n, w;
	char c = 1;
	if (GXR_LOAD(s->got) || !GXR_LOAD(s->groups)) { /* a second one, or nothing to cancel: the system's action */
		signal(sig, SIG_DFL);
		raise(sig); /* blocked until the handler returns, then it acts */
		errno = e;
		return;
	}
	GXR_STORE(s->got, sig);
	n = GXR_LOAD(s->n);
	for (i = 0; i < n && i < GXR_SIGFDS; i++)
		if ((w = GXR_LOAD(s->wfd[i])) > 0)
			(void)!write(w - 1, &c, 1);
	errno = e;
}
static void gxr_signals_init(void)
{
	struct sigaction sa;
	memset(&sa, 0, sizeof sa);
	sa.sa_handler = gxr_on_signal;
	sa.sa_flags = SA_RESTART; /* a C call in progress goes on (it can't be cancelled) */
	sigemptyset(&sa.sa_mask);
	sigaction(SIGINT, &sa, NULL);
	sigaction(SIGTERM, &sa, NULL);
}
/* this thread's pipe's read end, made (or taken over) the first time: -1 if none */
static int gxr_sigpipe(void)
{
	struct gxr_sigstate *s = gxr_sig();
	int *slot = gxr_sigslot(), i, n, zero, p[2];
	if (*slot)
		return s->rfd[*slot - 1];
	n = GXR_LOAD(s->n);
	for (i = 0; i < n && i < GXR_SIGFDS; i++) { /* one a thread that ended left */
		zero = 0;
		if (GXR_LOAD(s->wfd[i]) > 0 && GXR_CAS(s->busy[i], zero, 1)) {
			char b[64];
			while (read(s->rfd[i], b, sizeof b) > 0) {
			}
			*slot = i + 1;
			return s->rfd[i];
		}
	}
	if (pipe(p) != 0)
		return -1;
	for (i = 0; i < 2; i++) {
		fcntl(p[i], F_SETFL, fcntl(p[i], F_GETFL) | O_NONBLOCK);
		fcntl(p[i], F_SETFD, FD_CLOEXEC);
	}
	i = GXR_ADD(s->n, 1) - 1;
	if (i >= GXR_SIGFDS) {
		close(p[0]);
		close(p[1]);
		return -1;
	}
	s->rfd[i] = p[0];
	s->busy[i] = 1;
#if GXR_THREADS
	__atomic_store_n(&s->wfd[i], p[1] + 1, __ATOMIC_RELEASE); /* last: the handler reads it */
#else
	s->wfd[i] = p[1] + 1;
#endif
	*slot = i + 1;
	return p[0];
}
static void gxr_sigpipe_drain(int fd)
{
	char b[64];
	while (read(fd, b, sizeof b) > 0) {
	}
}
/* f(g, c) for this thread's open groups, until it returns 1: those each
 * task (and the thread's main) opened and is inside, innermost first
 * (inner, then prev). No list of their own: groups live on stacks. */
static void gxr_each_open(int (*f)(struct gxr_group *g, void *c), void *c)
{
	struct gxr_task *t = gxr_all, *u;
	struct gxr_group *g;
	for (;;) {
		u = t ? t : &gxr_main_task;
		for (g = u->inner; g; g = g->prev)
			if (f(g, c))
				return;
		if (!t)
			return;
		t = t->anext;
	}
}
/* is a task under g cancelled? body: g is the innermost group the task
 * opened (its body runs), so g's grace doesn't shield it. A timeout
 * cancels a group as from outside: its grace shields its tasks. */
static int gxr_chain_cancelled(const struct gxr_group *g, int body)
{
	for (; g; g = g->up, body = 0) {
		if (g->cancelled || (g->timedout && (body || g->grace <= 0)))
			return 1;
		if (g->grace > 0 && !body)
			return 0; /* shielded: g is cancelled itself once its grace ends */
		if (!g->up)
			return GXR_LOAD(gxr_sig()->got) != 0; /* a root group: SIGINT or SIGTERM cancels it */
	}
	return 0;
}
static int gxr_task_cancelled(const struct gxr_task *t)
{
	return t->inner ? gxr_chain_cancelled(t->inner, 1) : gxr_chain_cancelled(t->group, 0);
}
static int gxr_cancelled(void)
{
	return gxr_task_cancelled(gxr_self);
}
/* take a blocked task out of what it waits in, and make it ready */
static void gxr_unblock(struct gxr_task *t)
{
	if (t->waiting == GXR_W_READ || t->waiting == GXR_W_WRITE) {
		struct gxr_fdstate *s = t->wobj;
		struct gxr_task **l = t->waiting == GXR_W_WRITE ? &s->writers : &s->readers;
		while (*l && *l != t)
			l = &(*l)->next;
		if (*l) {
			*l = t->next;
			gxr_pending--;
		}
	} /* GXR_W_QUEUE: its nodes leave their queues as it resumes (gxr_wq_wait);
	   GXR_W_TIMER: the timer is left in the heap, stale (tseq) */
	t->waiting = GXR_W_NONE;
	gxr_ready(t);
}
static void gxr_cancelled_wake(void);
/* cancel g (leaving it early): its tasks, and those of every group below
 * it, see their waits fail; those blocked now are woken to see it */
static void gxr_group_cancel(struct gxr_group *g)
{
	if (g->cancelled)
		return;
	g->cancelled = 1;
	gxr_cancelled_wake();
}
/* blocked tasks that are cancelled now are woken to see it; groups with a
 * grace that a cancellation now reaches from outside start counting it */
static int gxr_grace_start(struct gxr_group *g, void *c)
{
	uint64_t *now = c;
	if (g->grace > 0 && !g->grace_at && !g->cancelled && gxr_chain_cancelled(g, 1)) {
		if (!*now)
			*now = gxr_now();
		g->grace_at = *now + (uint64_t)g->grace * 1000000u;
	}
	return 0;
}
static void gxr_cancelled_wake(void)
{
	struct gxr_task *t;
	uint64_t now = 0;
	for (t = gxr_all; t; t = t->anext)
		if (t->waiting != GXR_W_NONE && gxr_task_cancelled(t))
			gxr_unblock(t);
	t = &gxr_main_task; /* the thread's main, in a group's body */
	if (t->waiting != GXR_W_NONE && gxr_task_cancelled(t))
		gxr_unblock(t);
	gxr_each_open(gxr_grace_start, &now);
}
/* the earliest grace deadline of this thread's groups (0: none) */
static int gxr_grace_min(struct gxr_group *g, void *c)
{
	uint64_t *at = c;
	if (g->grace_at && !g->cancelled && (!*at || g->grace_at < *at))
		*at = g->grace_at;
	if (g->timeout_at && !g->timedout && !g->cancelled && (!*at || g->timeout_at < *at))
		*at = g->timeout_at;
	return 0;
}
static uint64_t gxr_grace_next(void)
{
	uint64_t at = 0;
	gxr_each_open(gxr_grace_min, &at);
	return at;
}
struct gxr_grace_due { uint64_t now; struct gxr_group *g; int timeout; };
static int gxr_grace_over(struct gxr_group *g, void *c)
{
	struct gxr_grace_due *d = c;
	if (g->cancelled)
		return 0;
	d->g = g;
	if (g->timeout_at && !g->timedout && d->now >= g->timeout_at)
		return d->timeout = 1;
	if (g->grace_at && d->now >= g->grace_at)
		return 1;
	d->g = NULL;
	return 0;
}
static void gxr_group_timedout(struct gxr_group *g); /* the emitter's: its error, TimedOut */
/* groups whose grace is over are cancelled; a signal not yet seen here is */
static void gxr_grace_fire(void)
{
	uint64_t now;
	if (GXR_LOAD(gxr_sig()->got) && !*gxr_sigseen()) {
		*gxr_sigseen() = 1;
		gxr_cancelled_wake();
	}
	if (!gxr_grace_next())
		return;
	now = gxr_now();
	for (;;) { /* one at a time: cancelling may start others' graces */
		struct gxr_grace_due d;
		d.now = now;
		d.g = NULL;
		d.timeout = 0;
		gxr_each_open(gxr_grace_over, &d);
		if (!d.g)
			return;
		if (d.timeout) { /* its body and (past a grace) its tasks see Cancelled */
			d.g->timedout = 1;
			gxr_group_timedout(d.g);
			gxr_cancelled_wake();
		} else {
			gxr_group_cancel(d.g);
		}
	}
}
/* taskgroup(timeout, grace) { }: g opens inside the running task's
 * innermost group; err: where its first failure goes (NULL: it can't fail) */
static void gxr_group_open(struct gxr_group *g, void *err, int64_t timeout, int64_t grace)
{
	struct gxr_task *self = gxr_self;
	g->live = 0;
	g->waiter = NULL;
	g->up = self->inner ? self->inner : self->group;
	g->cancelled = g->failed = 0;
	g->err = err;
	g->arena = gxr_cur;
	g->prev = self->inner;
	g->grace = grace;
	g->grace_at = 0;
	g->timeout_at = timeout > 0 ? gxr_now() + (uint64_t)timeout * 1000000u : 0;
	g->timedout = 0;
	GXR_ADD(gxr_sig()->groups, 1);
	self->inner = g;
	if (grace > 0 && gxr_chain_cancelled(g, 1)) /* opened where cancellation already is */
		g->grace_at = gxr_now() + (uint64_t)grace * 1000000u;
}
/* after its end (gxr_group_wait): the body is left */
static void gxr_group_close(struct gxr_group *g)
{
	gxr_self->inner = g->prev;
	GXR_ADD(gxr_sig()->groups, -1);
}
/* the running task, for ms milliseconds: 0, or 1 when it is cancelled */
static int gxr_sleep(int64_t ms, int line)
{
	if (gxr_cancelled())
		return 1;
	if (ms <= 0) {
		gxr_yield(line);
		return gxr_cancelled();
	}
	gxr_timer_add(gxr_now() + (uint64_t)ms * 1000000u, gxr_self, line);
	gxr_schedule(line);
	return gxr_cancelled();
}
/* the end of a group: its tasks first */
static void gxr_group_wait(struct gxr_group *g, int line)
{
	while (g->live) {
		g->waiter = gxr_self;
		gxr_schedule(line);
	}
}
static void gxr_task_main(void)
{
	struct gxr_task *t = gxr_self;
	struct gxr_group *g = t->group;
	gxr_fiber_done();
	gxr_reap();
	t->run(t->args);
	if (t->aprev) /* out of the live tasks */
		t->aprev->anext = t->anext;
	else
		gxr_all = t->anext;
	if (t->anext)
		t->anext->aprev = t->aprev;
	gxr_cleanups_run(&t->arena);
	gxr_chunks_free(t->arena.chunks, gxr_pool_debug());
	if (!--g->live && g->waiter) {
		gxr_ready(g->waiter);
		g->waiter = NULL;
	}
	t->group = NULL; /* ended: no fake stack to keep (AddressSanitizer) */
	t->next = gxr_dead;
	gxr_dead = t;
	gxr_schedule(0);
	abort(); /* never resumed */
}
/* a task running run(args), args being size bytes to copy; it starts when
 * the run queue reaches it */
static void gxr_spawn(struct gxr_group *g, void (*run)(void *), const void *args, size_t size, int line)
{
	struct gxr_task *t;
	char *top;
	if (size > GXR_STACK / 4)
		gxr_panic(line, "task arguments too large");
	if (gxr_spare) {
		t = gxr_spare;
		gxr_spare = t->next;
		gxr_nspare--;
	} else {
		char *base = mmap(NULL, GXR_STACK, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
		if (base == MAP_FAILED)
			gxr_panic(line, "out of memory (a task's stack)");
		if (mprotect(base, GXR_GUARD, PROT_NONE) != 0)
			gxr_panic(line, "cannot protect a task's stack");
		t = (struct gxr_task *)(base + GXR_STACK - ((sizeof *t + 63) & ~(size_t)63));
		t->stack = base;
	}
#if GXR_ASAN
	/* a dead task's last frames never returned: their redzones are still marked, on a reused
	 * stack or a new one mapped at the same place */
	__asan_unpoison_memory_region(t->stack + GXR_GUARD, (size_t)((char *)t - (t->stack + GXR_GUARD)));
#endif
	top = (char *)t - ((size + 63) & ~(size_t)63);
	memcpy(top, args, size);
	t->args = top;
	t->run = run;
	t->line = line;
	gxr_task_line = gxr_cur_line;
	t->group = g;
	t->inner = NULL;
	t->waiting = GXR_W_NONE;
	t->didx = 0;
	t->timedout = 0;
	t->aprev = NULL;
	t->anext = gxr_all;
	if (gxr_all)
		gxr_all->aprev = t;
	gxr_all = t;
	t->fake = NULL;
	memset(&t->arena, 0, sizeof t->arena);
	t->cur = &t->arena;
#ifdef GXR_PROV /* the spawner's locals outlive the task (its group waits) */
	t->prov = *gxr_prov_locals();
	/* and so does the group's arena; the chain beyond it is the spawner's */
	t->pout = (struct gxr_prov_out){ &t->arena, g->arena, *gxr_prov_outs() };
	t->outs = &t->pout;
#endif
	t->sbottom = t->stack + GXR_GUARD;
	t->ssize = (size_t)(top - (t->stack + GXR_GUARD));
#if GXR_SWITCH_ASM
	t->sp = gxr_stack_init(top, gxr_task_main);
#else
	if (getcontext(&t->uc) != 0)
		gxr_panic(line, "getcontext failed");
	t->uc.uc_stack.ss_sp = t->stack + GXR_GUARD;
	t->uc.uc_stack.ss_size = t->ssize;
	t->uc.uc_link = NULL;
	makecontext(&t->uc, gxr_task_main, 0);
#endif
	g->live++;
	gxr_ready(t);
	gxr_sched_point(line);
}
/* ---- channels ----
 * A channel holds up to cap values (an unbuffered one, cap 0, holds one,
 * and its sender waits until it is taken), in a ring of slots of esize
 * bytes. A value is copied in by the sender, its strings and slices into
 * chunks of its own (own[slot]), and copied out by the receiver into its
 * current arena; so no value refers to a task's memory. Waiting tasks queue
 * in order: senders for room, receivers for a value, unbuffered senders for
 * their value to be taken. */
struct gxr_chan {
	size_t cap, slots, head, n, esize;
	char *buf;
	struct gxr_chunk **own;
	uint64_t sent, taken;
	int closed;
	struct gxr_waitq senders, receivers, handoff;
};
static void gxr_wq_add(struct gxr_waitq *q, struct gxr_wnode *w)
{
	w->t = gxr_self;
	w->q = q;
	w->next = NULL;
	if (q->tail)
		q->tail->next = w;
	else
		q->head = w;
	q->tail = w;
}
/* w out of its queue, if it is still in one */
static void gxr_wq_remove(struct gxr_wnode *w)
{
	struct gxr_waitq *q = w->q;
	struct gxr_wnode *p = NULL, *x;
	if (!q)
		return;
	for (x = q->head; x && x != w; x = x->next)
		p = x;
	if (x) {
		if (p)
			p->next = w->next;
		else
			q->head = w->next;
		if (q->tail == w)
			q->tail = p;
	}
	w->q = NULL;
}
/* the running task waits through its n nodes (already queued) until one is
 * woken, it is cancelled or its deadline passes; then all leave their queues */
static void gxr_wq_wait(struct gxr_wnode *w, int n, int line)
{
	int i;
	gxr_self->waiting = GXR_W_QUEUE;
	gxr_schedule(line);
	for (i = 0; i < n; i++)
		gxr_wq_remove(&w[i]);
}
static void gxr_wq_wait1(struct gxr_waitq *q, int line)
{
	struct gxr_wnode w;
	gxr_wq_add(q, &w);
	gxr_wq_wait(&w, 1, line);
}
/* the first task still waiting in q is woken (a select's node whose task
 * another channel woke already is passed over and dropped) */
static void gxr_wq_wake1(struct gxr_waitq *q)
{
	struct gxr_wnode *w;
	while ((w = q->head)) {
		q->head = w->next;
		if (!q->head)
			q->tail = NULL;
		w->q = NULL;
		if (w->t->waiting == GXR_W_QUEUE) {
			w->t->waiting = GXR_W_NONE;
			gxr_ready(w->t);
			return;
		}
	}
}
static void gxr_wq_wakeall(struct gxr_waitq *q)
{
	while (q->head)
		gxr_wq_wake1(q);
}
static int gxr_wq_waiting(const struct gxr_waitq *q)
{
	const struct gxr_wnode *w;
	for (w = q->head; w; w = w->next)
		if (w->t->waiting == GXR_W_QUEUE)
			return 1;
	return 0;
}
static void gxr_chan_free(void *p)
{
	struct gxr_chan *c = p;
	size_t i;
	for (i = 0; i < c->n; i++)
		gxr_chunks_free(c->own[(c->head + i) % c->slots], gxr_pool_debug());
	free(c->buf);
	free(c->own);
}
/* a channel in the current arena (freed with it) */
static struct gxr_chan *gxr_chan_new(int64_t cap, size_t esize, int line)
{
	struct gxr_chan *c;
	if (cap < 0)
		gxr_panic(line, "a channel's capacity can't be negative");
	c = gxr_alloc(sizeof *c, line);
	memset(c, 0, sizeof *c);
	c->cap = (size_t)cap;
	c->slots = cap ? (size_t)cap : 1;
	c->esize = esize;
	if (!(c->buf = malloc(c->slots * esize)) || !(c->own = calloc(c->slots, sizeof *c->own)))
		gxr_panic(line, "out of memory");
	gxr_on_free(gxr_chan_free, c, line);
	return c;
}
/* own(x) with the copies in chunks of their own (an exact arena) */
static struct gxr_chunk *gxr_chan_own(void (*own)(void *, int), void *x, int line)
{
	struct gxr_arena a = { NULL, NULL, 0, NULL, NULL, 1, 0 }, *const sv = gxr_cur;
	gxr_cur = &a;
	own(x, line);
	gxr_cur = sv;
	return a.chunks;
}
/* v and its copies' chunks into the channel, which has room: its number */
static uint64_t gxr_chan_put(struct gxr_chan *c, const void *v, struct gxr_chunk *own)
{
	size_t i = (c->head + c->n) % c->slots;
	memcpy(c->buf + i * c->esize, v, c->esize);
	c->own[i] = own;
	c->n++;
	gxr_wq_wake1(&c->receivers);
	return ++c->sent;
}
/* the next value into v, its copies' chunks into *own; there is one */
static void gxr_chan_take(struct gxr_chan *c, void *v, struct gxr_chunk **own)
{
	memcpy(v, c->buf + c->head * c->esize, c->esize);
	*own = c->own[c->head];
	c->own[c->head] = NULL;
	c->head = (c->head + 1) % c->slots;
	c->n--;
	c->taken++;
	gxr_wq_wake1(&c->senders);
	gxr_wq_wakeall(&c->handoff);
}
/* v (esize bytes) and the chunks holding its copies, into the channel,
 * waiting at most ms milliseconds (< 0: no limit): 0, 1 when the task is
 * cancelled before the value is in the channel, 2 when the time ran out
 * first (a value already in it, waiting to be taken, counts as sent) */
static int gxr_chan_send(struct gxr_chan *c, const void *v, struct gxr_chunk *own, int64_t ms, int line)
{
	uint64_t me;
	int r = 0;
	if (gxr_cancelled()) {
		gxr_chunks_free(own, gxr_pool_debug());
		return 1;
	}
	if (ms >= 0)
		gxr_deadline(ms, line);
	while (!c->closed && c->n == c->slots) {
		gxr_wq_wait1(&c->senders, line);
		if (gxr_cancelled() || gxr_self->timedout) {
			r = gxr_cancelled() ? 1 : 2;
			break;
		}
	}
	if (r) {
		if (ms >= 0)
			gxr_deadline_end();
		gxr_chunks_free(own, gxr_pool_debug());
		return r;
	}
	if (c->closed) {
		if (ms >= 0)
			gxr_deadline_end();
		gxr_chunks_free(own, gxr_pool_debug());
		gxr_panic(line, "send on a closed channel");
	}
	me = gxr_chan_put(c, v, own);
	while (!c->cap && c->taken < me && !c->closed && !gxr_cancelled() && !gxr_self->timedout)
		gxr_wq_wait1(&c->handoff, line); /* unbuffered: until it is taken */
	if (ms >= 0)
		gxr_deadline_end();
	gxr_sched_point(line);
	return 0;
}
/* the next value into v, its copies' chunks into *own, waiting at most ms
 * milliseconds (< 0: no limit): 1, 0 once the channel is closed and
 * empty, -1 when the task is cancelled, -2 when the time ran out */
static int gxr_chan_recv(struct gxr_chan *c, void *v, struct gxr_chunk **own, int64_t ms, int line)
{
	int r = 1;
	if (gxr_cancelled())
		return -1;
	if (ms >= 0)
		gxr_deadline(ms, line);
	while (!c->n) {
		if (c->closed) {
			r = 0;
			break;
		}
		if (!c->cap) /* a select's send arm waits for a receiver */
			gxr_wq_wakeall(&c->senders);
		gxr_wq_wait1(&c->receivers, line);
		if (gxr_cancelled() || gxr_self->timedout) {
			r = gxr_cancelled() ? -1 : -2;
			break;
		}
	}
	if (ms >= 0)
		gxr_deadline_end();
	if (r <= 0)
		return r;
	gxr_chan_take(c, v, own);
	gxr_sched_point(line);
	return 1;
}
/* no more sends; receivers get what is left, then none */
static void gxr_chan_close(struct gxr_chan *c)
{
	c->closed = 1;
	gxr_wq_wakeall(&c->receivers);
	gxr_wq_wakeall(&c->senders);
	gxr_wq_wakeall(&c->handoff);
}
/* ---- select ----
 * An arm of a select: a send of *v (own: the copy of its strings and slices,
 * made only if it is sent) or a receive into *v (got: its copies' chunks;
 * closed: the channel was closed and empty, so none). */
struct gxr_selarm {
	struct gxr_chan *c;
	int send;
	void *v;
	void (*own)(void *, int);
	struct gxr_chunk *got;
	int closed;
	struct gxr_wnode w;
};
/* arm a ready: done (1), or not ready (0). A send on an unbuffered channel
 * is ready only while a receiver waits (it doesn't wait for the handoff). */
static int gxr_sel_try(struct gxr_selarm *a, int line)
{
	struct gxr_chan *c = a->c;
	if (a->send) {
		if (c->closed)
			gxr_panic(line, "send on a closed channel");
		if (c->n == c->slots || (!c->cap && !gxr_wq_waiting(&c->receivers)))
			return 0;
		gxr_chan_put(c, a->v, a->own ? gxr_chan_own(a->own, a->v, line) : NULL);
		return 1;
	}
	if (c->n) {
		gxr_chan_take(c, a->v, &a->got);
		return 1;
	}
	if (c->closed) {
		a->closed = 1;
		return 1;
	}
	return 0;
}
/* select over n arms, trying them from *turn on (each select statement
 * turns its own counter, so no arm starves and a run repeats): the arm
 * done, n for the default (dflt: no waiting) or once ms milliseconds have
 * passed (ms < 0: no limit), -1 when the task is cancelled. */
static int gxr_select(struct gxr_selarm *a, int n, unsigned *turn, int dflt, int64_t ms, int line)
{
	int start = n ? (int)(*turn % (unsigned)n) : 0, i, j, k = -1;
	(*turn)++;
	for (i = 0; i < n; i++) {
		a[i].got = NULL;
		a[i].closed = 0;
		a[i].w.q = NULL;
	}
	if (!dflt && gxr_cancelled())
		return -1;
	if (!dflt && ms >= 0)
		gxr_deadline(ms, line);
	for (;;) {
		for (j = 0; j < n && k < 0; j++)
			if (gxr_sel_try(&a[(start + j) % n], line))
				k = (start + j) % n;
		if (k >= 0)
			break;
		if (dflt)
			return n;
		if (gxr_cancelled() || gxr_self->timedout) {
			k = gxr_cancelled() ? -1 : n;
			break;
		}
		for (i = 0; i < n; i++) {
			if (!a[i].send && !a[i].c->cap) /* an unbuffered sender may wait for a receiver */
				gxr_wq_wakeall(&a[i].c->senders);
			gxr_wq_add(a[i].send ? &a[i].c->senders : &a[i].c->receivers, &a[i].w);
		}
		/* a node is the arm's own: the nodes are in the arms, not in a row */
		gxr_self->waiting = GXR_W_QUEUE;
		gxr_schedule(line);
		for (i = 0; i < n; i++)
			gxr_wq_remove(&a[i].w);
	}
	if (!dflt && ms >= 0)
		gxr_deadline_end();
	/* a wake-up this select had and didn't use goes to the next waiter */
	for (i = 0; i < n; i++) {
		if (i == k)
			continue;
		if (!a[i].send && a[i].c->n)
			gxr_wq_wake1(&a[i].c->receivers);
		else if (a[i].send && a[i].c->n < a[i].c->slots)
			gxr_wq_wake1(&a[i].c->senders);
	}
	if (k >= 0 && k < n)
		gxr_sched_point(line);
	return k;
}
/* what a library keeps per thread (lib/net's buffers) is freed by fn as
 * the thread ends */
static GXR_TLS void (*gxr_atexit_fns[8])(void);
static GXR_TLS int gxr_atexit_n;
static void gxr_thread_atexit(void (*fn)(void))
{
	if (gxr_atexit_n == 8)
		gxr_panic(0, "too many thread cleanups");
	gxr_atexit_fns[gxr_atexit_n++] = fn;
}
/* a thread's scheduler state, freed as the thread ends (parallel's workers) */
static void gxr_tasks_exit(void)
{
	size_t i;
	if (*gxr_sigslot()) { /* its signal pipe, open still, for the next thread */
		int k = *gxr_sigslot() - 1;
#if GXR_THREADS
		__atomic_store_n(&gxr_sig()->busy[k], 0, __ATOMIC_RELEASE);
#else
		gxr_sig()->busy[k] = 0;
#endif
		*gxr_sigslot() = 0;
		*gxr_sigwatched() = 0;
	}
	while (gxr_atexit_n > 0)
		gxr_atexit_fns[--gxr_atexit_n]();
	gxr_reap();
	while (gxr_spare) {
		struct gxr_task *t = gxr_spare;
		gxr_spare = t->next;
		munmap(t->stack, GXR_STACK);
	}
	gxr_nspare = 0;
	free(gxr_timers);
	gxr_timers = NULL;
	gxr_ntimers = gxr_ctimers = 0;
	for (i = 0; i < gxr_nfds; i++)
		if (gxr_fds[i]) {
			free(gxr_fds[i]->out);
			free(gxr_fds[i]);
		}
	free(gxr_fds);
	gxr_fds = NULL;
	gxr_nfds = 0;
	free(gxr_dirty);
	gxr_dirty = NULL;
	gxr_ndirty = gxr_cdirty = 0;
#if GXR_EPOLL
	if (gxr_epfd >= 0)
		close(gxr_epfd);
	gxr_epfd = -1;
#else
	free(gxr_pollfds);
	gxr_pollfds = NULL;
	gxr_cpollfds = 0;
#endif
}
