// A struct with lifetime parameters named without LT(...) takes '_' for
// each, as in Rust: fresh lifetimes in a signature, inferred in a body.
// A struct field has to name them.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

struct lifetimes(a) span {
  const char *ref(a) s;
  size_t n;
};

struct lifetimes(a) line {
  struct LT(span, a) text;
  struct span word; // expect-error: field 'word' needs lifetime arguments for 'struct span'
};

// one input: the result borrows from it
struct span first(const char *s) {
  struct span r = {s, 1};
  return r;
}

void set(struct span *sp, const char *s) {
  sp->s = s; // expect-error: stored borrow has lifetime
}

void dangling(void) {
  struct span sp = {NULL, 0};
  {
    char tmp[4] = "abc";
    sp = first(tmp);
  } // expect-error: 'tmp' does not live long enough
  puts(sp.s);
}

void freed(void) {
  char *buf = strdup("x");
  if (!buf)
    return;
  struct span sp = first(buf);
  free(buf); // expect-error: cannot free 'buf' because it is borrowed
  puts(sp.s);
}

void fine(void) {
  char *buf = strdup("x");
  if (!buf)
    return;
  struct span sp = first(buf);
  printf("%.*s\n", (int)sp.n, sp.s);
  free(buf);
}
