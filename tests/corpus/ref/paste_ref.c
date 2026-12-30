/* paste_ref: the logic of toybox's toys/posix/paste.c (landley/toybox 6a0c0ef,
 * Copyright 2012 Felix Janda <felix.janda@posteo.de>, 0BSD) on stdio, so as to
 * be the oracle for tests/corpus/paste.gx. The statements of paste_files and
 * do_paste are the original's, in the same order; utf8towc is mbrtowc in the
 * C.UTF-8 locale (valid input only), unescape is toybox's (lib/lib.c). */
#define _GNU_SOURCE
#include <locale.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <wchar.h>

static struct { char *d; int files; } TT;
static int Fs;
static FILE *toybuf[4096];

static int unescape(char c)
{
	char *from = "\\abefnrtv", *to = "\\\a\b\033\f\n\r\t\v";
	char *p = c ? strchr(from, c) : 0;

	return p ? to[p - from] : 0;
}

static int utf8towc(unsigned *wc, const char *s, int max)
{
	mbstate_t st;
	wchar_t w;
	size_t n;

	memset(&st, 0, sizeof st);
	if (!*s) { *wc = 0; return 0; }
	n = mbrtowc(&w, s, max, &st);
	if (n == (size_t)-1 || n == (size_t)-2) { *wc = (unsigned char)*s; return 1; }
	*wc = w;
	return n;
}

static void xputc(int c) { putchar(c); }

// \0 is weird, and -d "" is also weird.

static void paste_files(void)
{
  FILE **fps = toybuf;
  char *dpos, *dstr, *buf, c;
  int i, any, dcount, dlen, len, seq = Fs;

  // Loop through lines until no input left
  for (;;) {

    // Start of each line/file resets delimiter cycle
    dpos = TT.d;

    for (i = any = dcount = dlen = 0; seq || i<TT.files; i++) {
      size_t blen;
      unsigned wc;
      FILE *ff = seq ? *fps : fps[i];

      // Read and output line, preserving embedded NUL bytes.

      buf = 0;
      len = 0;
      if (!ff || 0>=(len = getline(&buf, &blen, ff))) {
        if (ff && ff!=stdin) fclose(ff);
        if (seq) return;
        fps[i] = 0;
        if (!any) continue;
      }
      dcount = any ? 1 : i;
      any = 1;

      // Output delimiters as necessary: not at beginning/end of line,
      // catch up if first few files had no input but a later one did.
      // Entire line with no input means no output.

      while (dcount) {

        // Find next delimiter, which can be "", \n, or UTF8 w/combining chars
        dstr = dpos;
        dlen = 0;
        dcount--;

        if (!*TT.d) {;}
        else if (*dpos == '\\') {
          if (*++dpos=='0') dpos++;
          else {
            dlen = 1;
            if ((c = unescape(*dpos))) {
              dstr = &c;
              dpos++;
            }
          }
        } else {
          while (0<(dlen = utf8towc(&wc, dpos, 99))) {
            dpos += dlen;
            if (!(dlen = wcwidth(wc))) continue;
            if (dlen<0) dpos = dstr+1;
            break;
          }
          dlen = dpos-dstr;
        }
        if (!*dpos) dpos = TT.d;

        if (dlen) fwrite(dstr, dlen, 1, stdout);
      }

      if (0<len) {
        fwrite(buf, len-(buf[len-1]=='\n'), 1, stdout);
        free(buf);
      }
    }

    // Only need a newline if we output something
    if (any) xputc('\n');
    else break;
  }
}

static int do_paste(FILE *f)
{
  FILE **fps = toybuf;

  fps[TT.files++] = f;
  if (Fs) {
    paste_files();
    xputc('\n');
    TT.files = 0;
  }
  return 0;
}

int main(int argc, char **argv)
{
	int c;

	setlocale(LC_CTYPE, "C.UTF-8");
	while ((c = getopt(argc, argv, "d:s")) != -1) {
		switch (c) {
		case 'd': TT.d = optarg; break;
		case 's': Fs = 1; break;
		default: return 1;
		}
	}
	if (!TT.d) TT.d = "\t";

	char **files = argv + optind, *dash[] = {"-", 0};
	if (!*files) files = dash;
	for (; *files; files++) {
		FILE *f = strcmp(*files, "-") ? fopen(*files, "r") : stdin;
		if (!f) { fflush(stdout); fprintf(stderr, "%s: %s: No such file or directory\n", argv[0], *files); return 1; }
		do_paste(f);
	}
	if (!Fs) paste_files();
	return 0;
}
