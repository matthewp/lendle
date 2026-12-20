// f04 FALSE POSITIVE: an init function for a struct the caller allocated. The
// owned fields of a `mut` parameter are assumed to hold values, so the first
// assignment "leaks". There is no way to say the parameter is uninitialized.
//
// Fixed with an annotation, as Rust needs &mut MaybeUninit<T> for the same
// thing: `struct sb *uninit b` borrows storage whose owned fields hold nothing
// yet; the callee must set them all, and the caller can't pass one that holds
// a value. Without it the assignment is still reported (it would leak if the
// struct was initialized), now with a note that says how to write this.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

struct sb { char *own data; size_t len, cap; };

static void sb_init(struct sb *uninit b) {
  b->data = malloc(16);
  b->len = 0;
  b->cap = 16;
}

static void sb_init_plain(struct sb *b) {
  b->data = malloc(16); // expect-error: assigning to 'b->data' leaks the owned pointer it held
  b->len = 0;
  b->cap = 16;
}

int main(void) {
  struct sb b;
  sb_init(&b);
  free(b.data);
  struct sb c;
  sb_init_plain(&c); // expect-error: use of uninitialized owned pointer 'c.data'
  free(c.data);
  return 0;
}
