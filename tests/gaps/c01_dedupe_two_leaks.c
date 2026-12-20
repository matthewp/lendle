// c01 (cgull trial, Lendle bug 1): diagnostics were deduplicated by
// (location, kind) alone, so two owned pointers leaking at the same '}'
// gave one error. In cgull's Book, `fns` and `topics` leak at one brace and
// only `topics` was reported. The key now includes the arguments (the
// variable or place the message names).
#include <stdlib.h>
#include "lendle.h"

void use(int *p);

void f(void) {
  int *a = calloc(4, sizeof *a);
  int *b = calloc(4, sizeof *b);
  use(a);
  use(b);
} // expect-error: 'a' leaks // expect-error: 'b' leaks

void g(int k) {
  char *own p = malloc(4);
  char *own q = malloc(4);
  if (k)
    return; // expect-error: 'p' leaks // expect-error: 'q' leaks
  free(p);
  free(q);
}
