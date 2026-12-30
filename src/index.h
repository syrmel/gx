#ifndef INDEX_H
#define INDEX_H
#include <stdio.h>
#include "ast.h"

/* gxc -i: the main file's declarations and name uses, as JSON (index.c). */
void index_file(FILE *out, const struct node *root);

#endif
