/* tests/faults/shim.c: an LD_PRELOAD library that fails one call.
 *
 *   FI_FUNC=write|read|open|malloc   which function to watch
 *   FI_AT=K                          fail the K-th call (1-based); 0 only counts
 *   FI_COUNT=FILE                    at exit, write the number of watched calls
 *
 * Failures (what a full disk, a signal, a missing file or no memory do):
 *   write   EIO, for write(2) on a descriptor that isn't stderr, and for stdio's
 *           fwrite, fputc, fputs and fflush on a stream that isn't stderr (the
 *           message must get out); fwrite returns 0, fflush EOF
 *   read    EINTR for read(2) on a descriptor above 2 (a program must retry),
 *           EIO for stdio's fread (0 items)
 *   open    EMFILE (open, openat, fopen)
 *   malloc  NULL, ENOMEM (malloc, calloc, realloc)
 * Calls count only once main has begun, so libc's and the loader's own are
 * not counted. Used by tests/faults.sh (make check-faults). */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <unistd.h>

static enum { F_NONE, F_WRITE, F_READ, F_OPEN, F_MALLOC } func;
static long at, calls;
static int armed;
static const char *countfile;
static __thread int busy;

static void report(void)
{
	FILE *f;

	armed = 0;
	if (!countfile || !(f = fopen(countfile, "w")))
		return;
	fprintf(f, "%ld\n", calls);
	fclose(f);
}

__attribute__((constructor)) static void init(void)
{
	const char *f = getenv("FI_FUNC"), *a = getenv("FI_AT");

	if (f)
		func = !strcmp(f, "write") ? F_WRITE : !strcmp(f, "read") ? F_READ : !strcmp(f, "open") ? F_OPEN :
		       !strcmp(f, "malloc") ? F_MALLOC : F_NONE;
	at = a ? atol(a) : 0;
	countfile = getenv("FI_COUNT");
	atexit(report);
	armed = 1;
}

/* is this the call to fail? */
static int hit(int which)
{
	if (!armed || func != which || busy)
		return 0;
	calls++;
	return at > 0 && calls == at;
}

#define REAL(name) ((typeof(&name))dlsym(RTLD_NEXT, #name))

ssize_t write(int fd, const void *b, size_t n)
{
	if (fd != 2 && hit(F_WRITE)) {
		errno = EIO;
		return -1;
	}
	return REAL(write)(fd, b, n);
}

ssize_t read(int fd, void *b, size_t n)
{
	if (fd > 2 && hit(F_READ)) {
		errno = EINTR;
		return -1;
	}
	return REAL(read)(fd, b, n);
}

int open(const char *path, int flags, ...)
{
	mode_t m = 0;
	va_list ap;

	va_start(ap, flags);
	if (flags & (O_CREAT | O_TMPFILE))
		m = va_arg(ap, mode_t);
	va_end(ap);
	if (hit(F_OPEN)) {
		errno = EMFILE;
		return -1;
	}
	return REAL(open)(path, flags, m);
}

int openat(int dir, const char *path, int flags, ...)
{
	mode_t m = 0;
	va_list ap;

	va_start(ap, flags);
	if (flags & (O_CREAT | O_TMPFILE))
		m = va_arg(ap, mode_t);
	va_end(ap);
	if (hit(F_OPEN)) {
		errno = EMFILE;
		return -1;
	}
	return REAL(openat)(dir, path, flags, m);
}

void *malloc(size_t n)
{
	void *p;

	if (hit(F_MALLOC)) {
		errno = ENOMEM;
		return NULL;
	}
	busy++; /* dlsym may malloc */
	p = REAL(malloc)(n);
	busy--;
	return p;
}

void *calloc(size_t a, size_t b)
{
	void *p;

	if (hit(F_MALLOC)) {
		errno = ENOMEM;
		return NULL;
	}
	busy++;
	p = REAL(calloc)(a, b);
	busy--;
	return p;
}

void *realloc(void *q, size_t n)
{
	void *p;

	if (hit(F_MALLOC)) {
		errno = ENOMEM;
		return NULL;
	}
	busy++;
	p = REAL(realloc)(q, n);
	busy--;
	return p;
}

/* stdio: libc's own write(2) and read(2) calls can't be interposed, so the
 * runtime's fwrite, fflush and fopen are watched where it calls them */
size_t fwrite(const void *b, size_t sz, size_t n, FILE *f)
{
	if (f != stderr && hit(F_WRITE)) {
		errno = EIO;
		return 0;
	}
	return REAL(fwrite)(b, sz, n, f);
}

int fputc(int c, FILE *f)
{
	if (f != stderr && hit(F_WRITE)) {
		errno = EIO;
		return EOF;
	}
	return REAL(fputc)(c, f);
}

int fputs(const char *s, FILE *f)
{
	if (f != stderr && hit(F_WRITE)) {
		errno = EIO;
		return EOF;
	}
	return REAL(fputs)(s, f);
}

int fflush(FILE *f)
{
	if (f != stderr && hit(F_WRITE)) {
		errno = EIO;
		return EOF;
	}
	return REAL(fflush)(f);
}

size_t fread(void *b, size_t sz, size_t n, FILE *f)
{
	if (f != stdin && hit(F_READ)) {
		errno = EIO;
		return 0;
	}
	return REAL(fread)(b, sz, n, f);
}

FILE *fopen(const char *path, const char *mode)
{
	if (hit(F_OPEN)) {
		errno = EMFILE;
		return NULL;
	}
	return REAL(fopen)(path, mode);
}
