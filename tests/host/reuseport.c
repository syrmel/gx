/* reuseport.c: cores.gx's network pattern in plain C, no G. A port is
 * probed (bound to 0, read, closed), three SO_REUSEPORT listeners take it,
 * and one client makes 30 short connections in turn, each accepted by
 * whichever listener the kernel picks, a byte each way, then closed. A
 * connect that isn't answered within 3 s is a stall: exit 1, else 0.
 * "reuseport keep" keeps the probe open as the first listener instead.
 *   cc -O2 -o reuseport reuseport.c
 *   seq 10000 | xargs -P 4 -I{} ./reuseport | sort | uniq -c
 * A stall here is a full connection-tracking table, not G and not
 * SO_REUSEPORT: each connection stays in it about two minutes, and when it
 * holds nf_conntrack_max entries new SYNs are dropped. Run many of these
 * under unshare -rn (the cores.gx stall). */
#define _DEFAULT_SOURCE 1 /* SO_REUSEPORT */
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

static int listener(int port)
{
	struct sockaddr_in6 a;
	int fd = socket(AF_INET6, SOCK_STREAM, 0), one = 1, zero = 0;

	setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
	setsockopt(fd, SOL_SOCKET, SO_REUSEPORT, &one, sizeof one);
	setsockopt(fd, IPPROTO_IPV6, IPV6_V6ONLY, &zero, sizeof zero);
	memset(&a, 0, sizeof a);
	a.sin6_family = AF_INET6;
	a.sin6_addr = in6addr_any;
	a.sin6_port = htons((unsigned short)port);
	if (bind(fd, (struct sockaddr *)&a, sizeof a) || listen(fd, 4096))
		return -1;
	fcntl(fd, F_SETFL, O_NONBLOCK);
	return fd;
}

/* as cores.gx: net.listen(0), its port, closed; with keep, left open (and
 * used as the first listener) */
static int probe(int keep, int *fd)
{
	struct sockaddr_in6 a;
	socklen_t n = sizeof a;
	int port;

	*fd = listener(0);
	if (*fd < 0 || getsockname(*fd, (struct sockaddr *)&a, &n))
		return -1;
	port = ntohs(a.sin6_port);
	if (!keep) {
		close(*fd);
		*fd = -1;
	}
	return port;
}

int main(int argc, char **argv)
{
	int keep = argc > 1 && strcmp(argv[1], "keep") == 0, ls[3], i, k, first;
	int port = probe(keep, &first);
	char c = 'x';

	if (port < 0)
		return puts("probe failed"), 2;
	for (k = 0; k < 3; k++)
		if ((ls[k] = k == 0 && keep ? first : listener(port)) < 0)
			return puts("listen failed (port taken meanwhile)"), 2;
	for (i = 0; i < 30; i++) {
		struct sockaddr_in a;
		struct pollfd p[4];
		int cfd = socket(AF_INET, SOCK_STREAM, 0), afd = -1, err = 0;
		socklen_t el = sizeof err;

		memset(&a, 0, sizeof a);
		a.sin_family = AF_INET;
		a.sin_port = htons((unsigned short)port);
		a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
		fcntl(cfd, F_SETFL, O_NONBLOCK);
		if (connect(cfd, (struct sockaddr *)&a, sizeof a) && errno != EINPROGRESS)
			return printf("connect: %s\n", strerror(errno)), 2;
		p[0].fd = cfd;
		p[0].events = POLLOUT;
		if (poll(p, 1, 3000) != 1) {
			printf("stall: connection %d to port %d unanswered for 3 s\n", i, port);
			return 1;
		}
		getsockopt(cfd, SOL_SOCKET, SO_ERROR, &err, &el);
		if (err)
			return printf("connect: %s\n", strerror(err)), 2;
		for (k = 0; k < 3; k++) {
			p[k].fd = ls[k];
			p[k].events = POLLIN;
		}
		if (poll(p, 3, 3000) < 1)
			return printf("accept: nothing in 3 s\n"), 2;
		for (k = 0; k < 3 && afd < 0; k++)
			if (p[k].revents & POLLIN)
				afd = accept(ls[k], NULL, NULL);
		if (afd < 0 || write(cfd, &c, 1) != 1 || read(afd, &c, 1) != 1 || write(afd, &c, 1) != 1)
			return printf("exchange failed\n"), 2;
		p[0].fd = cfd;
		p[0].events = POLLIN;
		poll(p, 1, 3000);
		if (read(cfd, &c, 1) != 1)
			return printf("reply failed\n"), 2;
		close(cfd);
		close(afd);
	}
	puts("ok");
	return 0;
}
