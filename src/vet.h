#ifndef VET_H
#define VET_H
#include <stdio.h>
#include "ast.h"

/* gxc -v: style findings in a parsed (not checked) program, the idioms the
 * language has gained that older code doesn't use yet. One line each on out,
 * "FILE:LINE:COL: vet RULE: advice", for the nodes of the main file only.
 * Returns how many. The rules are in vet.c, each naming the feature. */
int vet_file(FILE *out, const struct node *root);

#endif
