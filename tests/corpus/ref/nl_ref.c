/* nl_ref: the logic of toybox's toys/posix/nl.c (landley/toybox 6a0c0ef,
 * Copyright 2013 CE Strake <strake888@gmail.com>, 0BSD) on stdio and
 * <regex.h> instead of toybox's command framework: the oracle for
 * tests/corpus/nl.gx, because the host's nl (GNU) differs from the original
 * (it supplies the newline a last line lacks, refuses -w0, has no -E). The
 * statements of do_nl and nl_main are the original's, in the same order. */
#define _GNU_SOURCE
#include <regex.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static struct { char *s, *n, *b; long w, l, v; long lcount, slen; regex_t re; } TT;
static char toybuf[4096];

static void error_exit(const char *what, const char *arg, const char *name)
{
	fprintf(stderr, "%s: %s '%s'\n", name, what, arg);
	exit(1);
}

static void do_nl(char *line)
{
	int match = *TT.b != 'n';

	if (*TT.b == 'p') match = !regexec(&TT.re, line, 0, 0, 0);
	if (TT.l || *TT.b == 't')
		if (*line == '\n') match = TT.l && ++TT.lcount >= TT.l;
	if (match) {
		TT.lcount = 0;
		printf(toybuf, TT.w, TT.v++, TT.s);
	} else printf("%*c", (int)(TT.w+TT.slen), ' ');
	printf("%s", line);
}

int main(int argc, char **argv)
{
	char *clip = "", *end;
	int c, E = 0, status = 0;

	TT.w = 6; TT.v = 1;
	while ((c = getopt(argc, argv, "v:l:w:b:n:s:E")) != -1) {
		switch (c) {
		case 'v': TT.v = strtol(optarg, &end, 10); if (*end || !*optarg) error_exit("bad -v", optarg, argv[0]); break;
		case 'l': TT.l = strtol(optarg, &end, 10); if (*end || !*optarg) error_exit("bad -l", optarg, argv[0]); break;
		case 'w': TT.w = strtol(optarg, &end, 10); if (*end || !*optarg || TT.w < 0) error_exit("bad -w", optarg, argv[0]); break;
		case 'b': TT.b = optarg; break;
		case 'n': TT.n = optarg; break;
		case 's': TT.s = optarg; break;
		case 'E': E = 1; break;
		default: return 1;
		}
	}
	if (!TT.s) TT.s = "\t";
	TT.slen = strlen(TT.s);

	if (!TT.n || !strcmp(TT.n, "rn")); // default
	else if (!strcmp(TT.n, "ln")) clip = "-";
	else if (!strcmp(TT.n, "rz")) clip = "0";
	else error_exit("bad -n", TT.n, argv[0]);

	sprintf(toybuf, "%%%s%s", clip, "*ld%s");

	if (!TT.b) TT.b = "t";
	if (*TT.b=='p' && TT.b[1]) {
		if (regcomp(&TT.re, TT.b+1, REG_NOSUB|(E ? REG_EXTENDED : 0))) error_exit("bad regex", TT.b+1, argv[0]);
	} else if (!TT.b[0] || TT.b[1] || !strchr("atn", *TT.b))
		error_exit("bad -b", TT.b, argv[0]);

	// loopfiles_lines
	char **files = argv + optind, *dash[] = {"-", 0}, *line = 0;
	size_t cap = 0;
	if (!*files) files = dash;
	for (; *files; files++) {
		FILE *f = strcmp(*files, "-") ? fopen(*files, "r") : stdin;
		if (!f) { fprintf(stderr, "%s: %s: No such file or directory\n", argv[0], *files); status = 1; continue; }
		while (getline(&line, &cap, f) > 0) do_nl(line);
		if (f != stdin) fclose(f);
	}
	return status;
}
