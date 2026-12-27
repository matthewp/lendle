// b10 BYPASS (b06, k02): the "stored where the caller can see it" checks
// cover `param->field = x`, nested fields, `*param = value`, `*out = x`,
// `out[k] = x` and local aliases of those, but not an element of an array
// *field*: `t->v[i] = x` (or `*t->v = x`) is checked neither for a local's
// address nor for the field's lifetime.
// Rust: t.v[i] = &buf is E0597; = s with another lifetime is a lifetime
// error.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

// (not a bounds test: its indexing and pointer arithmetic go unchecked)
#pragma lendle no_bounds

struct lifetimes(a) argv_buf {
  const char *ref(a) v[8];
  int n;
};

void add_number(struct argv_buf *t, int x) {
  char buf[16];
  snprintf(buf, sizeof buf, "%d", x);
  t->v[t->n++] = buf; // expect-error: storing a reference to local variable 'buf' where the caller can see it
} // t->v[..] points into a dead frame

lifetimes(a, b) void add_arg(struct LT(argv_buf, a) *t, const char *ref(b) s) {
  t->v[t->n++] = s; // expect-error: stored borrow has lifetime 'b' but the field needs 'a'
}

void set_first(struct argv_buf *t) {
  char buf[4] = "x";
  *t->v = buf; // expect-error: storing a reference to local variable 'buf' where the caller can see it
}

// a plain field is checked (b06)
struct lifetimes(a) one {
  const char *ref(a) p;
};
void set_one(struct one *t) {
  char buf[4] = "x";
  t->p = buf; // expect-error: storing a reference to local variable 'buf' where the caller can see it
}

int main(int argc, char **argv) {
  (void)argv;
  struct argv_buf t = {{NULL}, 0};
  if (argc == 1) {
    add_number(&t, 42);
    puts(t.v[0]); // stack use after return
  } else if (argc == 2) {
    char *own tmp = strdup("tmp");
    if (!tmp)
      return 1;
    add_arg(&t, tmp); // t gets no loan of tmp: the signature says 'b
    free(tmp);
    puts(t.v[0]); // use after free
  } else {
    set_first(&t);
    puts(t.v[0]); // stack use after return
  }
  return 0;
}
