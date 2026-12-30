#ifndef UTIL_H
#define UTIL_H
#include <stddef.h>
#include "diag.h"

_Noreturn void die(const char *fmt, ...);
void *xrealloc(void *p, size_t n);
char *read_file(const char *path, size_t *len); /* "-" = stdin; NUL-terminated */


/* "Did you mean": the one of the n candidates (NULL entries and name itself
 * skipped) that is nearest to name, by edit distance (insert, delete,
 * replace, swap of neighbours) of 2 at most (1 for a name of 5 letters or
 * fewer, none for 2 or fewer), or NULL when none is that near or two are equally near. */
const char *nearest(const char *name, const char *const *cand, size_t n);

#endif
