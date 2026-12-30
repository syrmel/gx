#ifndef BORROW_H
#define BORROW_H
#include "ast.h"

struct checker;

/* Views of a list are borrows: fn's views of
 * lists are checked against the changes of their lists while live, and
 * kept out of memory; after the escape walk (callee summaries). */
void borrow_fn(struct checker *c, struct node *fn);
/* first, to a fixpoint: which parameters fn's result may view (sym->vrets); 1 if that grew */
int borrow_sum(struct checker *c, struct node *fn);

#endif
