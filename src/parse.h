#ifndef PARSE_H
#define PARSE_H
#include "arena.h"
#include "ast.h"

/* Parses a whole file; dies with file:line:col on the first error. Registers
 * the file (src_add): node lines carry its index. */
struct node *parse_file(struct arena *a, const char *path, const char *src);
int parse_errors(void); /* syntax errors reported so far (parsing goes on after them) */

#endif
