// KNOWN (README: writes into caller-visible memory are only partly
// checked: deeper paths and *out = borrow aren't).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

struct lifetimes(a) view {
  const char *ref(a) p;
};
struct lifetimes(a) wrap {
  struct LT(view, a) v;
};

void out_local(const char **out) {
  char tmp[8] = "abc";
  *out = tmp; // dangling in the caller // expect-error: storing a reference to local variable 'tmp' where the caller can see it
}

lifetimes(a) void deeper(struct LT(wrap, a) *w) {
  char tmp[8] = "abc";
  w->v.p = tmp; // dangling in the caller (param->a.b) // expect-error: storing a reference to local variable 'tmp' where the caller can see it
}

lifetimes(a, b) void wrong_lifetime(struct LT(wrap, a) *w, const char *ref(b) s) {
  w->v.p = s; // 'b stored where 'a is needed // expect-error: stored borrow has lifetime 'b' but the field needs 'a'
}
