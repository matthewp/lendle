// h38 HOLE (fixed): a borrow stored through a pointer that a call returned is recorded on
// that local pointer only, not on the object it points into.
#include <stdio.h>
#include <string.h>
#include "lendle.h"

struct lifetimes(a) holder { const char *ref(a) p; };
struct lifetimes(a) reg { struct LT(holder, a) slots[4]; };

// (unsafe only because lendle wrongly rejects this body: see f08. The signature is
// honest, and Rust accepts the same function.)
lifetimes(a, b) static unsafe struct LT(holder, a) *mut(b) slot(struct LT(reg, a) *mut(b) r, int i) {
  return &r->slots[i];
}

int main(void) {
  struct reg r = {{{""}, {""}, {""}, {""}}};
  {
    char tmp[16] = "temporary";
    struct holder *h = slot(&r, 0);
    h->p = tmp;          // r.slots[0].p now points at tmp
  } // expect-error: 'tmp' does not live long enough
  puts(r.slots[0].p);    // tmp is gone
  return 0;
}
