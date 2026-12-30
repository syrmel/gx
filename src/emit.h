#ifndef EMIT_H
#define EMIT_H
#include <stdio.h>
#include "arena.h"
#include "ast.h"

/* Writes one C11 translation unit for a checked AST. Lowers expressions in
 * place (hoisted operands become references to temporaries). Unless iso is
 * set, the output defines _POSIX_C_SOURCE 200809L before any #include. */
void emit_file(struct arena *a, FILE *out, const char *path, struct node *root, int iso);

/* Set (gxc -T): main runs the main file's tests instead of its fn main.
 * With no arguments it lists them ("N\tNAME" lines, NAME as written:
 * test "..."); with N it runs test N, and exits 1 if it returned an
 * error (2 on a panic, as always). */
extern int emit_tests;

/* Set (gxc -P): provenance checks, for testing the escape rules. After
 * every assignment, let, push, extend, map store and return, the program
 * panics if the stored value points into a pool that ends before the place
 * it was stored in (a local whose address is taken counts as its scope's
 * arena, so stores through pointers to it are checked too);
 * pools left under GX_POOL_DEBUG=1 are remembered, so a pointer into one
 * that was already freed panics too. Slow: a debugging build. */
extern int emit_prov;

#endif
