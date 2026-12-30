#ifndef FMT_H
#define FMT_H
#include <stdio.h>

/* Writes src in the canonical layout (gxc -f); lexical errors are fatal. */
void fmt_file(FILE *out, const char *path, const char *src);

#endif
