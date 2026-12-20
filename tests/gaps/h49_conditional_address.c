// h49 HOLE: `f(c ? &a : &b)` for a parameter with an effect (T *own
// *uninit, struct T *uninit, drop, clear): the effect is applied to the
// first arm only, as if it were certain; the second arm is left as it was.
// So `a` counts as filled/dropped/cleared when the callee really worked on
// `b`. (Through a local `p = c ? &a : &b` the alias is "one of several" and
// the effect becomes an obligation on p; this is the direct form.)
// Rust: after init(if c { &mut a } else { &mut b }) neither is definitely
// initialised; after a conditional drop both are "maybe moved".
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

struct sb {
  char *own s;
  size_t len;
};
void sb_init(struct sb *uninit b) {
  b->s = strdup("");
  b->len = 0;
}
void sb_free(struct sb *drop b) { free(b->s); }
void sb_clear(struct sb *clear b) {
  free(b->s);
  b->s = NULL;
  b->len = 0;
}
int fetch(char *own *uninit out) {
  *out = strdup("fetched");
  return *out ? 0 : -1;
}

// (a) out-only owner: the first arm counts as set
void pick_out(int second) {
  char *own a;
  char *own b = NULL;
  fetch(second ? &a : &b);
  free(a); // uninitialized when !second // expect-error: use of uninitialized owned pointer 'a'
  free(b);
}

// (b) drop: the first arm counts as dropped, the second as untouched
void pick_drop(int first) {
  struct sb x, y;
  sb_init(&x);
  sb_init(&y);
  sb_free(first ? &x : &y);
  free(y.s); // double free when !first // expect-error: use of moved value 'y.s'
} // and x.s leaks when !first // expect-error: 'x.s' leaks

// (c) clear: the first arm counts as NULL
void pick_clear(int first) {
  struct sb x, y;
  sb_init(&x);
  sb_init(&y);
  sb_clear(first ? &x : &y);
  free(y.s);
} // x.s leaks when !first // expect-error: 'x.s' leaks

int main(int argc, char **argv) {
  (void)argv;
  if (argc == 1)
    pick_out(0);
  else if (argc == 2)
    pick_drop(0);
  else
    pick_clear(0);
  return 0;
}
