// &r->field through `S<a> *mut(b) r` lives for b (Rust: &mut r.field is
// &'b mut Field<'a>); the struct's own lifetime stays in what it points to.
#include <stdio.h>
#include "lendle.h"

// (not a bounds test: its indexing and pointer arithmetic go unchecked)
#pragma lendle no_bounds

struct lifetimes(a) holder { const char *ref(a) p; };
struct lifetimes(a) reg { struct LT(holder, a) slots[4]; int n; };

lifetimes(a, b) static struct LT(holder, a) *mut(b) slot(struct LT(reg, a) *mut(b) r, int i) {
  return &r->slots[i];
}

lifetimes(a, b) static int *mut(b) count(struct LT(reg, a) *mut(b) r) {
  return &r->n;
}

// ...but not for a: the caller's borrow of the struct ends first
lifetimes(a, b) static struct LT(holder, a) *mut(a) too_long(struct LT(reg, a) *mut(b) r) {
  return &r->slots[0]; // expect-error: returned borrow has lifetime 'b' but the signature promises 'a'
}

// what the struct holds still has lifetime a
lifetimes(a, b) static const char *ref(a) held(struct LT(reg, a) *ref(b) r) {
  return r->slots[0].p;
}

int main(void) {
  struct reg r = {{{"a"}, {"b"}, {"c"}, {"d"}}, 4};
  slot(&r, 1)->p = "z";
  *count(&r) = 2;
  struct holder *mut(_) h = too_long(&r);
  puts(h->p);
  puts(held(&r));
  return 0;
}
