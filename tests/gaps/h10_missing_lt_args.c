// A struct with lifetime parameters used without LT(...) silently loses
// all tracking of its borrowed fields.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

struct lifetimes(a) holder {
  const char *ref(a) p;
};

// (a) store a short-lived borrow into the caller's struct
void keep(struct holder *h, const char *s) { h->p = s; } // expect-error: stored borrow has lifetime

void caller(void) {
  struct holder h = {NULL};
  {
    char tmp[8] = "hi";
    keep(&h, tmp);
  }
  puts(h.p); // tmp is gone
}

// (b) by value: the result is said to borrow 'other', but returns v.p
const char *pick(struct holder v, const char *other) { // expect-error: cannot infer which parameter the pointer returned by 'pick' borrows from
  (void)other;
  return v.p;
}

void caller2(void) {
  char *buf = strdup("x");
  if (!buf)
    return;
  struct holder h = {buf};
  const char *r = pick(h, "lit");
  free(buf);
  puts(r); // use after free
}

// (c) a local of the bare type keeps a dangling borrow across a scope
struct holder make(const char *s) {
  struct holder h = {s};
  return h;
}
void caller3(void) {
  struct holder h = {NULL};
  {
    char tmp[8] = "hi";
    h = make(tmp);
  } // expect-error: 'tmp' does not live long enough
  puts(h.p);
}
