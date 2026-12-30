/* ---- blocks: a C call that may block runs on a thread of a pool ----
 * gxr_blocking_run(fn, arg, line): the calling task waits while a pool
 * thread runs fn(arg), and the other tasks of its thread go on. The pool
 * is started by the first call: GX_BLOCKING_THREADS threads (default 4)
 * taking jobs from one queue. The arguments and the result are C values in
 * arg, on the task's stack; fn must not call back into G (a blocks
 * declaration takes no callback). The task waits on a pipe (the fd wait
 * the scheduler has) that the worker writes when it is done, and nothing
 * cancels that wait: the worker may be writing into the task's memory, so
 * the task can't leave until the call returns; a cancelled or timed out
 * task sees it at its next wait. With no other task alive the call runs in
 * place (nothing could run meanwhile), and with tcc (no threads here)
 * always. */
#ifdef __TINYC__
static void gxr_blocking_run(void (*fn)(void *), void *arg, int line)
{
	(void)line;
	fn(arg);
}
#else
struct gxr_bjob {
	void (*fn)(void *);
	void *arg;
	int wfd;                /* the pipe's write end: one byte when done */
	int err;                /* the call's errno, given back to the task */
	struct gxr_bjob *next;
};
static pthread_mutex_t gxr_bmu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t gxr_bcv = PTHREAD_COND_INITIALIZER;
static struct gxr_bjob *gxr_bhead, *gxr_btail;
static int gxr_bstarted;
static void *gxr_bworker(void *unused)
{
	(void)unused;
	for (;;) {
		struct gxr_bjob *j;
		int fd, e;
		char one = 1;

		pthread_mutex_lock(&gxr_bmu);
		while (!gxr_bhead)
			pthread_cond_wait(&gxr_bcv, &gxr_bmu);
		j = gxr_bhead;
		gxr_bhead = j->next;
		if (!gxr_bhead)
			gxr_btail = NULL;
		pthread_mutex_unlock(&gxr_bmu);
		errno = 0;
		j->fn(j->arg);
		e = errno;
		fd = j->wfd; /* once the byte is written the task goes on and j is gone */
		j->err = e;
		__atomic_thread_fence(__ATOMIC_RELEASE);
		while (write(fd, &one, 1) < 0 && errno == EINTR) {
		}
	}
	return NULL;
}
static void gxr_bstart(int line)
{
	const char *s = getenv("GX_BLOCKING_THREADS");
	long n = s ? strtol(s, NULL, 10) : 4;
	long i;
	sigset_t all, old;

	if (n < 1)
		n = 4;
	if (n > 256)
		n = 256;
	sigfillset(&all); /* signals go to the thread that runs G */
	pthread_sigmask(SIG_BLOCK, &all, &old);
	for (i = 0; i < n; i++) {
		pthread_t id;

		if (pthread_create(&id, NULL, gxr_bworker, NULL) != 0) {
			pthread_sigmask(SIG_SETMASK, &old, NULL);
			if (i == 0)
				gxr_panic(line, "blocks: can't start a thread");
			return;
		}
		pthread_detach(id);
	}
	pthread_sigmask(SIG_SETMASK, &old, NULL);
	gxr_bstarted = 1;
}
/* pipes, kept for the next call: a pipe is two descriptors and two system calls */
static GXR_TLS int gxr_bpipes[8][2];
static GXR_TLS int gxr_bnpipes;
/* wait until fd is readable, whatever happens to the task meanwhile */
static void gxr_fd_wait_always(int fd, int line)
{
	struct gxr_fdstate *s = gxr_fd(fd, line);

	gxr_self->next = s->readers;
	s->readers = gxr_self;
	gxr_self->waiting = GXR_W_READ;
	gxr_self->wobj = s;
	gxr_pending++;
	gxr_fd_arm(fd, s);
	gxr_schedule(line);
}
static void gxr_blocking_run(void (*fn)(void *), void *arg, int line)
{
	struct gxr_bjob j;
	int p[2];
	char b;

	if (!gxr_all) { /* no other task of this thread: nothing could run meanwhile */
		fn(arg);
		return;
	}
	if (gxr_bnpipes > 0) {
		p[0] = gxr_bpipes[--gxr_bnpipes][0];
		p[1] = gxr_bpipes[gxr_bnpipes][1];
	} else {
		if (pipe(p) != 0)
			gxr_panic(line, "blocks: out of descriptors");
		fcntl(p[0], F_SETFL, fcntl(p[0], F_GETFL) | O_NONBLOCK);
		fcntl(p[0], F_SETFD, FD_CLOEXEC);
		fcntl(p[1], F_SETFD, FD_CLOEXEC);
	}
	j.fn = fn;
	j.arg = arg;
	j.wfd = p[1];
	j.err = 0;
	j.next = NULL;
	pthread_mutex_lock(&gxr_bmu);
	if (!gxr_bstarted)
		gxr_bstart(line);
	if (gxr_btail)
		gxr_btail->next = &j;
	else
		gxr_bhead = &j;
	gxr_btail = &j;
	pthread_cond_signal(&gxr_bcv);
	pthread_mutex_unlock(&gxr_bmu);
	for (;;) { /* the byte is there once the worker is done with j and arg */
		gxr_fd_wait_always(p[0], line);
		if (read(p[0], &b, 1) == 1)
			break;
	}
	__atomic_thread_fence(__ATOMIC_ACQUIRE);
	errno = j.err;
	if (gxr_bnpipes < 8) {
		gxr_bpipes[gxr_bnpipes][0] = p[0];
		gxr_bpipes[gxr_bnpipes++][1] = p[1];
	} else {
		gxr_fd_close(p[0], line);
		close(p[1]);
	}
}
#endif
