// f08 FALSE POSITIVE: returning the address of a field or element reached through
// a `mut(b)` pointer to a struct with lifetime `a`. The new borrow inherits the
// struct's inner `a` loans, so it is reported as having lifetime 'a.
#include <stdio.h>
#include "lendle.h"

struct lifetimes(a) holder { const char *ref(a) p; };
struct lifetimes(a) reg { struct LT(holder, a) slots[4]; int n; };

lifetimes(a, b) static struct LT(holder, a) *mut(b) slot(struct LT(reg, a) *mut(b) r, int i) {
  return &r->slots[i]; // reported: returned borrow has lifetime 'a' but the signature promises 'b' // known-fp: returned borrow has lifetime 'a' but the signature promises 'b'
}
lifetimes(a, b) static int *mut(b) count(struct LT(reg, a) *mut(b) r) {
  return &r->n; // reported the same way // known-fp: returned borrow has lifetime 'a' but the signature promises 'b'
}

int main(void) {
  struct reg r = {{{"a"}, {"b"}, {"c"}, {"d"}}, 4};
  slot(&r, 1)->p = "z";
  *count(&r) = 2;
  puts(r.slots[1].p);
  return 0;
}
