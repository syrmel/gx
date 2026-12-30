#ifndef TIDY_H
#define TIDY_H
#include <stdio.h>

/* Writes the emitter's C (len bytes of text) to out without the static
 * functions nothing reachable names and without #line directives that
 * change nothing (see tidy.c for the layout it relies on). */
void tidy_c(const char *text, size_t len, FILE *out);

#endif
