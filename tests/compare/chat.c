/* chat [-t THREADS] [PORT]: the chat protocol of examples/gchat.gx in C,
 * for make compare. A client sends "JOIN room"; then every line it sends
 * goes to everyone in the room (itself included) as "room line". A client
 * whose first line is SHUTDOWN stops the server. Default port 7072.
 *
 * Each of THREADS threads (default 1) has its own listener on the port
 * (SO_REUSEPORT: the kernel spreads connections) and its own epoll; the
 * rooms are shared, each behind a mutex, and each connection's output
 * buffer behind one of its own. A line is appended to every member's
 * buffer; whoever makes a buffer non-empty flushes it at the end of its
 * epoll round (one write per connection per round, however many lines),
 * and a write that would block leaves the rest to the owner's EPOLLOUT.
 * Connection structs are recycled, never freed, so a flush queued by
 * another thread is always safe. */
#define _GNU_SOURCE
#include <errno.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/epoll.h>
#include <sys/socket.h>
#include <unistd.h>

#define LINE 4096
#define BUCKETS 4096

struct room;

struct conn {
	pthread_mutex_t mu; /* guards out*, dead, watching */
	char *out;
	size_t outlen, outcap;
	int dead, watching;
	int fd, ep;         /* the socket; its owner thread's epoll */
	struct room *room;  /* the owner's alone, as are in, inlen, next */
	size_t idx;         /* its place in room->m, under room->mu */
	char in[LINE];
	size_t inlen;
	struct conn *next;  /* the owner's free list */
};

struct room {
	pthread_mutex_t mu;
	struct conn **m;
	size_t n, cap;
	char *name;
	size_t len;
	struct room *next;
};

static pthread_mutex_t rooms_mu = PTHREAD_MUTEX_INITIALIZER;
static struct room *rooms[BUCKETS];
static int port = 7072;

static void *xrealloc(void *p, size_t n)
{
	if (!(p = realloc(p, n))) {
		perror("chat: realloc");
		exit(1);
	}
	return p;
}

static struct room *room_named(const char *name, size_t len)
{
	unsigned long h = 5381;
	struct room *r;
	size_t i;

	for (i = 0; i < len; i++)
		h = h * 33 + (unsigned char)name[i];
	pthread_mutex_lock(&rooms_mu);
	for (r = rooms[h % BUCKETS]; r; r = r->next)
		if (r->len == len && memcmp(r->name, name, len) == 0)
			break;
	if (!r) {
		r = xrealloc(NULL, sizeof *r);
		memset(r, 0, sizeof *r);
		pthread_mutex_init(&r->mu, NULL);
		r->name = xrealloc(NULL, len);
		memcpy(r->name, name, len);
		r->len = len;
		r->next = rooms[h % BUCKETS];
		rooms[h % BUCKETS] = r;
	}
	pthread_mutex_unlock(&rooms_mu);
	return r;
}

/* write what c holds; EPOLLOUT on while some is left. Any thread. */
static void flush(struct conn *c)
{
	pthread_mutex_lock(&c->mu);
	if (!c->dead && c->outlen > 0) {
		ssize_t w = write(c->fd, c->out, c->outlen);

		if (w > 0) {
			memmove(c->out, c->out + w, c->outlen - (size_t)w);
			c->outlen -= (size_t)w;
		} else if (w < 0 && errno != EAGAIN && errno != EINTR) {
			c->dead = 1; /* the owner drops it when it reads the error */
			c->outlen = 0;
		}
	}
	if ((c->outlen > 0) != c->watching) {
		struct epoll_event ev;

		c->watching = c->outlen > 0;
		ev.events = EPOLLIN | (c->watching ? EPOLLOUT : 0);
		ev.data.ptr = c;
		epoll_ctl(c->ep, EPOLL_CTL_MOD, c->fd, &ev);
	}
	pthread_mutex_unlock(&c->mu);
}

struct round {
	struct conn **dirty;
	size_t n, cap;
};

static void deliver(struct round *rd, struct room *r, const char *line, size_t len)
{
	char msg[2 * LINE];
	size_t mlen = r->len + 1 + len + 1, i;

	memcpy(msg, r->name, r->len);
	msg[r->len] = ' ';
	memcpy(msg + r->len + 1, line, len);
	msg[mlen - 1] = '\n';
	pthread_mutex_lock(&r->mu);
	for (i = 0; i < r->n; i++) {
		struct conn *m = r->m[i];

		pthread_mutex_lock(&m->mu);
		if (!m->dead) {
			if (m->outlen == 0 && !m->watching) { /* we flush it */
				if (rd->n == rd->cap) {
					rd->cap = rd->cap ? 2 * rd->cap : 256;
					rd->dirty = xrealloc(rd->dirty, rd->cap * sizeof *rd->dirty);
				}
				rd->dirty[rd->n++] = m;
			}
			if (m->outlen + mlen > m->outcap) {
				m->outcap = 2 * (m->outlen + mlen);
				m->out = xrealloc(m->out, m->outcap);
			}
			memcpy(m->out + m->outlen, msg, mlen);
			m->outlen += mlen;
		}
		pthread_mutex_unlock(&m->mu);
	}
	pthread_mutex_unlock(&r->mu);
}

static void join(struct conn *c, struct room *r)
{
	pthread_mutex_lock(&r->mu);
	if (r->n == r->cap) {
		r->cap = r->cap ? 2 * r->cap : 16;
		r->m = xrealloc(r->m, r->cap * sizeof *r->m);
	}
	c->idx = r->n;
	r->m[r->n++] = c;
	pthread_mutex_unlock(&r->mu);
	c->room = r;
}

/* the owner closes c and keeps the struct for its next connection */
static void drop(struct conn *c, struct conn **free_list)
{
	struct room *r = c->room;

	if (r) {
		pthread_mutex_lock(&r->mu);
		r->m[c->idx] = r->m[--r->n];
		r->m[c->idx]->idx = c->idx;
		pthread_mutex_unlock(&r->mu);
	}
	pthread_mutex_lock(&c->mu);
	c->dead = 1;
	c->outlen = 0;
	close(c->fd);
	pthread_mutex_unlock(&c->mu);
	c->next = *free_list;
	*free_list = c;
}

/* read what c sent and act on its whole lines; 0: drop it */
static int readable(struct conn *c, struct round *rd)
{
	ssize_t got = read(c->fd, c->in + c->inlen, LINE - c->inlen);
	char *p, *nl, *end;

	if (got < 0 && (errno == EAGAIN || errno == EINTR))
		return 1;
	if (got <= 0)
		return 0;
	c->inlen += (size_t)got;
	p = c->in;
	end = c->in + c->inlen;
	while ((nl = memchr(p, '\n', (size_t)(end - p)))) {
		size_t len = (size_t)(nl - p);

		if (c->room)
			deliver(rd, c->room, p, len);
		else if (len == 8 && memcmp(p, "SHUTDOWN", 8) == 0)
			exit(0);
		else if (len > 5 && memcmp(p, "JOIN ", 5) == 0)
			join(c, room_named(p + 5, len - 5));
		else
			return 0;
		p = nl + 1;
	}
	if (p == c->in && c->inlen == LINE)
		return 0; /* a line too long */
	c->inlen = (size_t)(end - p);
	memmove(c->in, p, c->inlen);
	return 1;
}

static void *serve(void *arg)
{
	struct sockaddr_in a;
	struct epoll_event ev, evs[256];
	struct round rd = {NULL, 0, 0};
	struct conn *free_list = NULL;
	int one = 1, ln, ep;

	(void)arg;
	ln = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK, 0);
	memset(&a, 0, sizeof a);
	a.sin_family = AF_INET;
	a.sin_port = htons((unsigned short)port);
	setsockopt(ln, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
	setsockopt(ln, SOL_SOCKET, SO_REUSEPORT, &one, sizeof one);
	if (ln < 0 || bind(ln, (struct sockaddr *)&a, sizeof a) != 0 || listen(ln, 4096) != 0) {
		perror("chat: listen");
		exit(1);
	}
	ep = epoll_create1(0);
	ev.events = EPOLLIN;
	ev.data.ptr = NULL;
	epoll_ctl(ep, EPOLL_CTL_ADD, ln, &ev);
	for (;;) {
		int n = epoll_wait(ep, evs, 256, -1), i;
		size_t k;

		for (i = 0; i < n; i++) {
			struct conn *c = evs[i].data.ptr;

			if (!c) {
				int fd;

				while ((fd = accept4(ln, NULL, NULL, SOCK_NONBLOCK)) >= 0) {
					if ((c = free_list)) {
						free_list = c->next;
					} else {
						c = xrealloc(NULL, sizeof *c);
						memset(c, 0, sizeof *c);
						pthread_mutex_init(&c->mu, NULL);
					}
					setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
					pthread_mutex_lock(&c->mu);
					c->fd = fd;
					c->ep = ep;
					c->dead = c->watching = 0;
					c->outlen = 0;
					pthread_mutex_unlock(&c->mu);
					c->room = NULL;
					c->inlen = 0;
					ev.events = EPOLLIN;
					ev.data.ptr = c;
					epoll_ctl(ep, EPOLL_CTL_ADD, fd, &ev);
				}
				continue;
			}
			if ((evs[i].events & (EPOLLIN | EPOLLHUP | EPOLLERR)) && !readable(c, &rd)) {
				drop(c, &free_list);
				continue;
			}
			if (evs[i].events & EPOLLOUT)
				flush(c);
		}
		for (k = 0; k < rd.n; k++)
			flush(rd.dirty[k]);
		rd.n = 0;
	}
	return NULL;
}

int main(int argc, char **argv)
{
	pthread_t *th;
	int threads = 1, i = 1;

	if (argc > 2 && strcmp(argv[1], "-t") == 0) {
		threads = atoi(argv[2]);
		i = 3;
	}
	if (i < argc)
		port = atoi(argv[i++]);
	if (i != argc || threads < 1 || port <= 0) {
		fprintf(stderr, "usage: chat [-t THREADS] [PORT]\n");
		return 2;
	}
	signal(SIGPIPE, SIG_IGN);
	th = xrealloc(NULL, (size_t)threads * sizeof *th);
	for (i = 0; i < threads; i++)
		if (pthread_create(&th[i], NULL, serve, NULL) != 0) {
			perror("chat: pthread_create");
			return 1;
		}
	for (i = 0; i < threads; i++)
		pthread_join(th[i], NULL);
	return 0;
}
