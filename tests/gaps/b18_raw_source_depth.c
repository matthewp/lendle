// b18 FIXED: the depth bound fails closed (an expression too deep to
// follow counts as raw).
//
// b18 BYPASS of [raw-deref] (silent; a bound that fails open): a raw
// pointer under more than 256 nested operators (casts, `+ 0`, commas) is
// no longer seen as raw, and is dereferenced without `unsafe`.
//
// Nobody writes this by hand; a macro that expands to pointer arithmetic
// per element, or generated code, can. Every other depth limit in lendle
// fails closed (`[nesting-depth]`, "gave up"); this one returns "not
// raw". 200 levels are refused, 300 are accepted.
//
// Rust: no bound: any expression of type `*mut T` needs `unsafe` to
// dereference.
// Cause: core/analyze.c raw_source(): `for (int d = 0; e >= 0 && d <
// 256; d++) ... return false;`. Returning true (raw) at the bound would
// fail closed.
#include <stdio.h>
#include <stdlib.h>
#include "lendle.h"

struct node {
  struct node *raw prev;
  struct node *own next;
  int value;
};
struct list {
  struct node *own head;
  struct node *raw tail;
};

static int shallow(const struct list *l) {
  return (l->tail + 0 + 0)->value; // expect-error: dereferencing raw pointer
}
static int deep(const struct list *l) {
  // l->tail, plus zero 300 times
  return (l->tail + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0 + 0)->value; // expect-error: dereferencing raw pointer
}

int main(void) {
  struct list l = {NULL, NULL};
  struct node *own n = malloc(sizeof *n);
  if (!n)
    return 1;
  n->value = 1;
  n->prev = NULL;
  n->next = NULL;
  l.tail = n;
  int r = shallow(&l);
  free(n);
  r += deep(&l); // the tail is stale
  printf("%d\n", r);
  return 0;
}
