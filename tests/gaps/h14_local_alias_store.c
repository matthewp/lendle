// A borrow stored through a local pointer to another local (a pointer to
// a pointer, or a pointer to a struct) is recorded on the pointer, not on
// the local it points to.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

struct lifetimes(a) view {
  const char *ref(a) p;
  size_t n;
};

// (a) through a pointer to a pointer
void via_pp(void) {
  const char *r = "lit";
  const char **pr = &r;
  {
    char tmp[4] = "abc";
    *pr = tmp;
  } // expect-error: 'tmp' does not live long enough
  puts(r); // tmp is gone
}

// (b) through a pointer to a struct value
void via_struct_ptr(void) {
  struct LT(view, _) v = {NULL, 0};
  struct LT(view, _) *pv = &v;
  {
    char tmp[4] = "abc";
    pv->p = tmp;
    pv->n = 3;
  } // expect-error: 'tmp' does not live long enough
  printf("%.*s\n", (int)v.n, v.p); // tmp is gone
}

// (c) the owner is freed instead
void via_struct_ptr_free(void) {
  char *buf = strdup("hello");
  if (!buf)
    return;
  struct LT(view, _) v = {NULL, 0};
  struct LT(view, _) *pv = &v;
  pv->p = buf;
  free(buf); // expect-error: cannot free 'buf' because it is borrowed
  puts(v.p); // use after free
}
