// b14 FIXED: stores through alias chains and decayed-array aliases are
// checked as stores into the place they name.
//
// (as found:)
// b14 BYPASS (b06, b10, h53: stores into memory the caller can see). A
// local's address stored through a parameter is an error for `x->p`,
// `x[0].p`, `(x + 1)->p`, `(c ? x : y)->p`, `(&*x)->p`, a copied alias
// (`b = a; b->p`), a pointer to the parameter (`(*pp)->p`), a cast, a
// comma, a statement expression: 20 of 25 spellings tried are caught.
// The store-side versions of this round's place and type holes are not:
//   (a) `(*&x)->p = buf`            (h63: the `*&` round trip)
//   (b) `auto a = x; a->p = buf;`   (h61: a deduced-type alias)
//   (c) `**ppp = buf`               (h60: one more pointer level)
//   (d) `struct view *a = x->arr; a->p = buf;` (h65: an alias made by
//       array decay)
// Each leaves a pointer into a dead stack frame in the caller's struct.
// Rust: E0597 (`buf` does not live long enough) for every spelling.
// Matrix: `escape_local__*` has param field, nested field, array field,
// out, global, returned slot, setter, region field. Missing: the same
// place-spelling and reached-through axes as h60 / h61 / h63 / h65, on
// the escape rows.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

struct lifetimes(a) view {
  const char *ref(a) p;
};
struct lifetimes(a) table {
  struct LT(view, a) arr[2];
};

// the plain spelling is caught
void plain(struct view *x) {
  char buf[16] = "plain";
  x->p = buf; // expect-error: storing a reference to local variable 'buf' where the caller can see it
}

void round_trip(struct view *x) {
  char buf[16] = "round trip";
  (*&x)->p = buf; // expect-error: storing a reference to local variable 'buf' where the caller can see it
}

void deduced_alias(struct view *x) {
  char buf[16] = "auto";
  auto a = x;
  a->p = buf; // expect-error: storing a reference to local variable 'buf' where the caller can see it
}

void three_levels(struct view *x) {
  char buf[16] = "three levels";
  const char **pp = &x->p;
  const char ***ppp = &pp;
  **ppp = buf; // expect-error: storing a reference to local variable 'buf' where the caller can see it
}

void decayed_alias(struct table *t) {
  char buf[16] = "decayed";
  struct view *a = t->arr;
  a->p = buf; // expect-error: storing a reference to local variable 'buf' where the caller can see it
}

static void smash(void) { // reuse the dead frame
  volatile char pad[128];
  memset((char *)pad, 'X', sizeof pad);
}

int main(int argc, char **argv) {
  (void)argv;
  struct view v = {""};
  struct table t = {{{""}, {""}}};
  switch (argc) {
  case 1: round_trip(&v); break;
  case 2: deduced_alias(&v); break;
  case 3: three_levels(&v); break;
  case 4:
    decayed_alias(&t);
    v = t.arr[0];
    break;
  default: plain(&v); break;
  }
  smash();
  puts(v.p); // stack use after return
  return 0;
}
