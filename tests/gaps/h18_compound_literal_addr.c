// The address of a compound literal carries no borrow: it can be returned
// or outlive its block.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

struct pt {
  int x, y;
};

// (a) returned (clang itself warns here; lendle is silent)
const struct pt *origin(const struct pt *unused) {
  (void)unused;
  return &(struct pt){0, 0}; // expect-error: returning a reference to local variable 'compound literal'
}

// (b) kept after its block ends
int after_block(void) {
  const int *p;
  {
    p = (int[]){1, 2, 3};
  } // known-gap: does not live long enough
  return p[0];
}

// (c) stored in a longer-lived struct
struct lifetimes(a) holder {
  const struct pt *ref(a) at;
};
int held(void) {
  struct LT(holder, _) h = {NULL};
  {
    h.at = &(struct pt){1, 2};
  } // known-gap: does not live long enough
  return h.at->x;
}
