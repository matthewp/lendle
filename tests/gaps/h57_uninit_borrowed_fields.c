// h57 HOLE: `T *uninit p` makes the callee fill every *owned* field, and
// `T *ref(a) *uninit out` every borrowed out-pointer, but a borrowed field
// (ref/mut) of an uninit struct needn't be set. After the init call the
// caller's struct counts as initialized and the garbage pointer is used.
// (A local `struct view v; use(v.p);` isn't caught either: only owned
// fields have an "uninitialized" state. clang's -Wuninitialized doesn't see
// through the call.)
// Rust: every field must be initialised before the struct exists.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

struct lifetimes(a) cursor {
  const char *ref(a) pos;
  char *own scratch;
  size_t line;
};

void cursor_init(struct cursor *uninit c) {
  c->scratch = NULL;
  c->line = 1;
} // c->pos never set // known-gap: 'c->pos' is not initialized before returning, but 'c' is an uninit parameter

int main(void) {
  struct cursor c;
  cursor_init(&c);
  if (c.pos) // known-gap: use of uninitialized
    putchar(*c.pos); // wild read
  free(c.scratch);
  return 0;
}
