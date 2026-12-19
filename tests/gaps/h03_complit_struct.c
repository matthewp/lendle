// A struct value built with a compound literal does not carry the borrows
// of what was put in it.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

struct lifetimes(a) view {
  const char *ref(a) p;
  size_t n;
};

// (a) assigned in an inner scope, used after the array is gone
void dangling_assign(void) {
  struct LT(view, _) v = {NULL, 0};
  {
    char tmp[8] = "abc";
    v = (struct LT(view, _)){tmp, 3};
  } // expect-error: 'tmp' does not live long enough
  fwrite(v.p, 1, v.n, stdout); // tmp is gone
}

// (b) the view outlives the owner it points into
void freed_owner(void) {
  char *buf = strdup("hello");
  if (!buf)
    return;
  struct LT(view, _) v = {NULL, 0};
  v = (struct LT(view, _)){buf, 5};
  free(buf); // expect-error: cannot free 'buf' because it is borrowed
  fwrite(v.p, 1, v.n, stdout); // use after free
}

// (c) returned: a view of a local array
lifetimes(a) struct LT(view, a) make_local(const char *ref(a) s) {
  char tmp[8] = "abc";
  (void)s;
  return (struct LT(view, a)){tmp, 3}; // expect-error: returning a reference to local variable 'tmp'
}

// (d) the same in an initializer of an array of structs
void array_of_views(void) {
  char *buf = strdup("hello");
  if (!buf)
    return;
  struct LT(view, _) vs[1] = {{buf, 5}};
  free(buf); // expect-error: cannot free 'buf' because it is borrowed
  fwrite(vs[0].p, 1, vs[0].n, stdout); // use after free
}
