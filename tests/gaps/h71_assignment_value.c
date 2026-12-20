// h71 FIXED: an assignment's value is the place assigned, so `a = b = x`
// moves x into b and then b into a.
//
// (as found:)
// h71 HOLE: the value of an assignment expression. In `a = b = strdup(s)`
// the right-hand side of the outer assignment is the value of `b = ...`.
// The checker gives that value the allocation again, not a move out of
// `b` (or a borrow of it), so both variables own it; in `take(a =
// strdup(s))` the argument is moved into the callee and `a` still owns
// it; in `r = (a = strdup(s))` the borrow `r` holds no loan on `a`.
// Two owned fields set in one statement (`x->key = x->val = strdup(s)`)
// is the realistic slip: the struct is freed field by field later.
// (`if ((p = f()) == NULL)` is unaffected: a comparison doesn't take the
// value anywhere.)
// Rust: an assignment has type `()`, so `a = b = x` is E0308; written out,
// `b = x; a = b;` moves out of b and using b again is E0382.
// Matrix: values come from a variable or a call in every cell. Missing
// column: the expression a moved or borrowed value comes from (variable,
// call, `?:`, comma, statement expression [f20], assignment expression,
// cast, compound literal).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

struct pair {
  char *own key;
  char *own val;
};
void take(char *own p);

// (a) two owners from one allocation
static void chained(const char *s) {
  char *own a, *own b;
  a = b = strdup(s); // (a takes it from b: caught at the second free)
  free(a);
  free(b); // double free // expect-error: use of moved value 'b'
}

// (b) two owned fields: freed field by field later
static void pair_same(struct pair *p, const char *s) {
  free(p->key);
  free(p->val);
  p->key = p->val = strdup(s); // (key takes it from val: caught at the return)
} // expect-error: 'p->val' is moved out of a borrowed struct and not replaced before returning

// (c) moved into a callee and kept
static void passed(const char *s) {
  char *own a;
  take(a = strdup(s)); // take() frees it
  free(a); // double free // expect-error: use of moved value 'a'
}

// (d) a borrow of the assigned owner holds no loan
static void borrowed(const char *s) {
  char *own a;
  const char *r = (a = strdup(s));
  free(a); // expect-error: cannot free 'a' because it is borrowed
  if (r)
    puts(r); // use after free
}

// written out, each is caught
static void written_out(const char *s) {
  char *own a, *own b;
  b = strdup(s);
  a = b;
  free(a);
  free(b); // expect-error: use of moved value 'b'
}

int main(int argc, char **argv) {
  (void)argv;
  struct pair p = {NULL, NULL};
  switch (argc) {
  case 1: chained("a"); break;
  case 2: pair_same(&p, "b"); break;
  case 3: passed("c"); break;
  case 4: borrowed("d"); break;
  default: written_out("e"); break;
  }
  free(p.key);
  free(p.val); // after pair_same: double free
  return 0;
}

void take(char *own p) { free(p); }
