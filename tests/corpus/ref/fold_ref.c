/* fold_ref: the logic of toybox's toys/posix/fold.c (landley/toybox 6a0c0ef,
 * Copyright 2023 Rob Landley <rob@landley.net>, 0BSD) on stdio, so as to be
 * the oracle for tests/corpus/fold.gx. The statements of do_fold are the
 * original's, in the same order; utf8towc is mbrtowc in the C.UTF-8 locale
 * (valid input only: an invalid byte is one character of its own, as in the
 * port), and every FILE is read once (the original's fold_main, read
 * literally, calls loopfiles and loopfiles_rw on the same list). */
#define _GNU_SOURCE
#include <locale.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <wchar.h>
#include <wctype.h>

static long TTw = 80;
static int Fb, Fs;

static int utf8towc(unsigned *cc, const char *s, int max)
{
	mbstate_t st;
	wchar_t wc;
	size_t n;

	memset(&st, 0, sizeof st);
	if (!*s) { *cc = 0; return 0; }
	n = mbrtowc(&wc, s, max, &st);
	if (n == (size_t)-1 || n == (size_t)-2) { *cc = (unsigned char)*s; return 1; }
	*cc = wc;
	return n;
}

static void xwrite(int fd, char *s, long n) { (void)fd; fwrite(s, 1, n, stdout); }

static void do_fold(FILE *fp)
{
	char *rr = 0, *ss;
	size_t cap = 0;
	long ii, bb, ww, width, space;
	unsigned cc;

	// Note: not bothering to handle embedded NUL bytes, they truncate the line.

	// Loop reading/printing lines
	while (getdelim(&rr, &cap, '\n', fp) > 0) for (ss = rr, ii = width = space = 0;;) {
		// Parse next character's byte length and column width
		bb = ww = 1;
		if (ss[ii]<32) ww = Fb;
		if (Fb) cc = ss[ii];
		else {
			if ((bb = utf8towc(&cc, ss+ii, 4))>0 && (ww = wcwidth(cc))<0) ww = 0;
			if (cc=='\t') ww = 8-(width&7);
		}

		// Did line end?
		if (!cc || cc=='\r' || cc=='\n') {
			if (cc) ii++;
			if (ii) {
				xwrite(1, ss, ii);
				ss += ii;
				ii = width = space = 0;
			} else {
				break;
			}

		// backspace?
		} else if (!Fb && cc=='\b') {
			if (width) width--;
			ii++;

		// Is it time to wrap?

		} else if (width+ww>TTw && ss[ii+bb]!='\b'
		           && (ii || !strchr("\r\n", ss[ii+bb])))
		{
			if (!ii) ii += bb;
			if (!space) space = ii;

			cc = ss[space];
			ss[space] = '\n';
			xwrite(1, ss, space+1);
			ss += space;
			*ss = cc;
			ii = width = space = 0;

		// move the cursor
		} else {
			ii += bb;
			width += ww;
			if (Fs && iswspace(cc)) space = ii;
		}
	}
	free(rr);
}

int main(int argc, char **argv)
{
	int c, status = 0;
	char *end;

	setlocale(LC_CTYPE, "C.UTF-8");
	while ((c = getopt(argc, argv, "bsw:")) != -1) {
		switch (c) {
		case 'b': Fb = 1; break;
		case 's': Fs = 1; break;
		case 'w':
			TTw = strtol(optarg, &end, 10);
			if (*end || !*optarg || TTw < 1) { fprintf(stderr, "%s: bad -w '%s'\n", argv[0], optarg); return 1; }
			break;
		default: return 1;
		}
	}
	char **files = argv + optind, *dash[] = {"-", 0};
	if (!*files) files = dash;
	for (; *files; files++) {
		FILE *f = strcmp(*files, "-") ? fopen(*files, "r") : stdin;
		if (!f) { fprintf(stderr, "%s: %s: No such file or directory\n", argv[0], *files); status = 1; continue; }
		do_fold(f);
		if (f != stdin) fclose(f);
	}
	return status;
}
