// struct LT(view, r) *ref(a) v: the struct holds borrows of 'r and is
// itself borrowed for 'a, so 'r outlives 'a (Rust's implied bounds). A
// borrow of 'r may be returned under 'a, as a slice type's getter
// returns a pointer to an element, and the caller's result borrows both
// the struct and what it borrows.
#include <stddef.h>
#include <stdlib.h>
#include "lendle.h"

struct lifetimes(r) view {
  const int *ref(r) ptr;
  size_t len;
} slice(ptr, len);

lifetimes(r) slice_impl(view) static struct LT(view, r) view_of(const int *ref(r) p, size_t n) {
  struct LT(view, r) v = {p, n};
  return v;
}

lifetimes(a, r) slice_impl(view) static const int *ref(a)
    view_ref(const struct LT(view, r) *ref(a) v, size_t i) {
  if (i >= v->len)
    abort();
  return &v->ptr[i];
}

// ('r itself is fine too)
lifetimes(a, r) const int *ref(r) view_base(const struct LT(view, r) *ref(a) v) {
  return v->ptr;
}

// 'b is unrelated to 'r: what the view borrows can't be promised for it
lifetimes(a, b, r) const int *ref(b) view_other(const struct LT(view, r) *ref(a) v,
                                                const int *ref(b) x) {
  (void)x;
  return v->ptr; // expect-error: returned borrow has lifetime 'r' but the signature promises 'b'
}

int read_one(void) {
  int *own a = calloc(4, sizeof(int));
  if (!a)
    return 0;
  struct view v = view_of(a, 4);
  const int *p = view_ref(&v, 1);
  int k = *p;
  free(a);
  return k;
}

int read_after_free(void) {
  int *own a = calloc(4, sizeof(int));
  if (!a)
    return 0;
  struct view v = view_of(a, 4);
  const int *p = view_ref(&v, 1);
  free(a); // expect-error: cannot free 'a' because it is borrowed
  return *p;
}
