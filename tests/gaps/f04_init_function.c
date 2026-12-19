// f04 FALSE POSITIVE: an init function for a struct the caller allocated. The
// owned fields of a `mut` parameter are assumed to hold values, so the first
// assignment "leaks". There is no way to say the parameter is uninitialized.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

struct sb { char *own data; size_t len, cap; };

static void sb_init(struct sb *b) {
  b->data = malloc(16); // reported: assigning to 'b->data' leaks the owned pointer it held // known-fp: assigning to 'b->data' leaks the owned pointer it held
  b->len = 0;
  b->cap = 16;
}

int main(void) {
  struct sb b;
  sb_init(&b);
  free(b.data);
  return 0;
}
