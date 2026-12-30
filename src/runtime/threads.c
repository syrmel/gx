/* ---- threads ----
 * parallel(n, arg, work): n threads, each running work(i, n, arg) with
 * arenas of its own (and a task scheduler of its own: the runtime's state
 * is thread-local), while the caller waits. The checker made sure work
 * doesn't write through arg, so the threads may read it at once. When all
 * are done, the caller's current arena adopts what they allocated outside
 * pools: results may point into it. */
struct gxr_worker {
	pthread_t id;
	int32_t i, n;
	void (*run)(void *ctx, int32_t i, int32_t n);
	void *ctx;
	struct gxr_chunk *chunks;     /* the worker's global arena, after it ran */
	struct gxr_cleanup *cleanups;
};
static void *gxr_worker_main(void *p)
{
	struct gxr_worker *w = p;
#if GXR_FAULT
	gxr_fault_thread(&w, GXR_THREAD_STACK, "a parallel worker");
#endif
	w->run(w->ctx, w->i, w->n);
#if GXR_TASKS
	gxr_tasks_exit();
#endif
	w->chunks = gxr_global.chunks;
	w->cleanups = gxr_global.cleanups;
	gxr_chunks_free(gxr_scratch.chunks, 0); /* print's: nobody points into it */
	gxr_chunkcache_free(); /* what its pools gave back */
#if GXR_FAULT
	gxr_fault_end();
#endif
	return NULL;
}
/* a's chunks and cleanups gain the worker's (freed with a from now on) */
static void gxr_adopt(struct gxr_arena *a, struct gxr_worker *w)
{
	struct gxr_chunk *c = w->chunks;
	struct gxr_cleanup *k = w->cleanups;
	if (c) {
		while (c->next)
			c = c->next;
		if (a->chunks) { /* after the chunk a allocates from */
			c->next = a->chunks->next;
			a->chunks->next = w->chunks;
		} else {
			a->chunks = w->chunks;
		}
	}
	if (k) {
		while (k->next)
			k = k->next;
		k->next = a->cleanups;
		a->cleanups = w->cleanups;
	}
}
/* run(ctx, i, n) for i in 0..n, each on a thread of its own; returns when
 * all have */
static void gxr_parallel(int64_t n64, void (*run)(void *, int32_t, int32_t), void *ctx, int line)
{
	struct gxr_worker *w;
	pthread_attr_t at;
	int32_t i, n;
	if (n64 < 0)
		gxr_panic(line, "parallel: a negative number of workers");
	if (n64 > 65536)
		gxr_panic(line, "parallel: more than 65536 workers");
	n = (int32_t)n64;
	if (!n)
		return;
	if (!gxr_seed[0]) /* one hash key in every thread: maps cross between them */
		gxr_seed_init();
	gxr_pool_debug(); /* read once, before any thread could */
	if (!(w = calloc((size_t)n, sizeof *w)))
		gxr_panic(line, "out of memory");
	/* the stack size said, not the C library's default (128 KB on musl) */
	if (pthread_attr_init(&at) != 0 || pthread_attr_setstacksize(&at, GXR_THREAD_STACK) != 0)
		gxr_panic(line, "parallel: cannot set a thread's stack size");
	for (i = 0; i < n; i++) {
		w[i].i = i;
		w[i].n = n;
		w[i].run = run;
		w[i].ctx = ctx;
		if (pthread_create(&w[i].id, &at, gxr_worker_main, &w[i]) != 0)
			gxr_panic(line, "parallel: cannot start a thread");
	}
	pthread_attr_destroy(&at);
	for (i = 0; i < n; i++)
		pthread_join(w[i].id, NULL);
	for (i = 0; i < n; i++)
		gxr_adopt(gxr_cur, &w[i]);
	free(w);
}
