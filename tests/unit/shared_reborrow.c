// A borrow taken through a shared borrow stored in a struct (&t->pa[i],
// with pa a ref(a) field) lives as long as that borrow, not as long as
// the pointer to the struct it was reached through (Rust: a shared
// reference is Copy; a reborrow through one is bounded by its lifetime
// only). Through a mutable borrow it stays bounded by the path.
#include "lendle.h"

// (not a bounds test: its indexing and pointer arithmetic go unchecked)
#pragma lendle no_bounds

struct s {
  int x;
};
struct lifetimes(a, b) two {
  struct s *ref(a) pa;
  struct s *ref(b) pb;
  struct s *mut(a) ma;
};

lifetimes(a, b) const struct s *ref(a) right_lt(const struct LT(two, a, b) *t, int i) {
  return &t->pa[i];
}

lifetimes(a, b) const int *ref(a) right_field(const struct LT(two, a, b) *t, int i) {
  return &t->pa[i].x;
}

lifetimes(a, b) const struct s *ref(a) wrong_lt(const struct LT(two, a, b) *t, int i) {
  return &t->pb[i]; // expect-error: returned borrow has lifetime 'b' but the signature promises 'a'
}

lifetimes(a, b) const struct s *ref(a) through_mut(const struct LT(two, a, b) *t, int i) {
  return &t->ma[i]; // expect-error: returned borrow has lifetime '_' but the signature promises 'a'
}

lifetimes(a, b) const int *ref(a) local_holder(const struct LT(two, a, b) *t) {
  struct LT(two, a, b) c = *t;
  return &c.pa->x;
}

const int *ref(static) to_local(void) {
  struct s v = {1};
  struct LT(two, _, _) c = {&v, &v, 0};
  return &c.pa->x; // expect-error: returning a reference to local variable 'v'
}
