// h53 HOLE: a store through a pointer that a call returned, when the
// pointer leads into memory the caller can see. `*out = x` and
// `v->p = x` are checked against the destination's lifetime (c13, b06),
// and so is a local alias of the parameter, but not `*slot(out) = x`: the
// result of slot() is a borrow of `out` whose pointee has out's lifetime,
// and the store through it is recorded on a temporary. A local's address,
// or a borrow of another lifetime, gets out this way.
// (h38 fixed the same shape for a local struct; region stores through a
// call result are caught.)
// Rust: *slot(out) = &buf is E0597; = s with another lifetime is a
// lifetime error.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

struct lifetimes(a) names {
  const char *ref(a) first;
  const char *ref(a) last;
  int n;
};

// where the next name goes
lifetimes(a, b) const char *ref(a) *mut(b) names_slot(struct LT(names, a) *mut(b) t) {
  return t->n++ ? &t->last : &t->first;
}

void add_default(struct names *t) {
  char buf[16];
  snprintf(buf, sizeof buf, "anon%d", t->n);
  *names_slot(t) = buf; // expect-error: storing a reference to local variable 'buf' where the caller can see it
} // t->first points into a dead frame

lifetimes(a, b) void add_other(struct LT(names, a) *t, const char *ref(b) s) {
  *names_slot(t) = s; // expect-error: stored borrow has lifetime 'b' but the field needs 'a'
}

// the direct stores are caught
void add_direct(struct names *t) {
  char buf[16] = "x";
  t->first = buf; // expect-error: storing a reference to local variable 'buf' where the caller can see it
}

int main(int argc, char **argv) {
  (void)argv;
  struct names t = {NULL, NULL, 0};
  if (argc == 1) {
    add_default(&t);
    puts(t.first); // stack use after return
  } else {
    char *own tmp = strdup("tmp");
    if (!tmp)
      return 1;
    add_other(&t, tmp); // t gets no loan of tmp: the signature says 'b
    free(tmp);
    puts(t.first); // use after free
  }
  return 0;
}
