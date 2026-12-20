// b13 FIXED (fail closed): an owner read or freed through one of two places
// (a ?: expression) is an error ([untracked-place]); as a call argument it
// is handled as before.
//
// (as found:)
// b13 BYPASS (h49): `c ? &a : &b` is handled when it is a call argument
// with an effect (`sb_free(c ? &a : &b)` marks both, weakly). When the
// same conditional is the *base of a place*, nothing is recorded:
// `free((c ? &a : &b)->data)`, `free(*(c ? &p : &q))`, and with pointer
// parameters `free((c ? x : y)->data)`. Neither struct loses its owner as
// far as the checker knows, so both are freed again, and a function that
// frees a field of one of two borrowed structs returns without a word.
// (A local `struct sb *z = c ? &a : &b; free(z->data);` is caught: the
// inexact alias must put the field back. The direct form skips that.)
// Rust: `drop((if c { &mut a } else { &mut b }).data)` is E0507.
// Matrix: `caller_drop__cond` covers the conditional as an effect
// argument. Missing: the conditional (and the inexact alias generally) as
// the base of a place in the ownership rows (use after free, double free,
// use after move).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

struct sb {
  char *own data;
  size_t len;
};
void sb_init(struct sb *uninit b, const char *s);
void sb_free(struct sb *drop b);

// the h49 form is caught
static void argument(int c) {
  struct sb a, b;
  sb_init(&a, "a");
  sb_init(&b, "b");
  sb_free(c ? &a : &b);
  free(a.data); // expect-error: use of moved value 'a.data'
  free(b.data); // expect-error: use of moved value 'b.data'
}

// (a) a field of one of two local structs
static void field(int c) {
  struct sb a, b;
  sb_init(&a, "a");
  sb_init(&b, "b");
  free((c ? &a : &b)->data); // frees one of them // expect-error: lendle can't track the owned pointer read through one of two places (a ?: expression), so it can't free it
  free(a.data); // one of these is a double free (follow-on: the free above is refused)
  free(b.data);
}

// (b) one of two owners
static void owner(int c) {
  char *own p = strdup("p"), *own q = strdup("q");
  free(*(c ? &p : &q)); // expect-error: lendle can't track the owned pointer read through one of two places (a ?: expression), so it can't free it
  free(p); // (follow-on: the free above is refused)
  free(q);
}

// (c) one of two borrowed structs: the caller keeps a freed field
static void param(struct sb *x, struct sb *y, int c) {
  free((c ? x : y)->data); // expect-error: lendle can't track the owned pointer read through one of two places (a ?: expression), so it can't free it
} // (follow-on: the free above is refused)

int main(int argc, char **argv) {
  (void)argv;
  struct sb x, y;
  sb_init(&x, "x");
  sb_init(&y, "y");
  switch (argc) {
  case 1: field(1); break;
  case 2: owner(0); break;
  case 3: param(&x, &y, 1); break;
  default: argument(1); break;
  }
  sb_free(&x); // after param: double free
  sb_free(&y);
  return 0;
}

void sb_init(struct sb *uninit b, const char *s) {
  b->data = strdup(s);
  b->len = strlen(s);
}
void sb_free(struct sb *drop b) { free(b->data); }
