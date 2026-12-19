// Owned fields of a local struct declared without an initializer are
// "unknown", so they can be read and freed while uninitialized.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

struct box {
  char *own data;
  size_t len;
};

void free_garbage(void) {
  struct box b;
  free(b.data); // uninitialized pointer // expect-error: use of uninitialized owned pointer 'b.data'
}

void read_garbage(void) {
  struct box b;
  b.len = 0;
  puts(b.data); // uninitialized pointer // expect-error: use of uninitialized owned pointer 'b.data'
}
