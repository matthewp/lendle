// Freeing or moving *pp, where pp points at a local owner, does not touch
// the owner's state.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

void sink(char *own p) { free(p); }

// (a) free through the pointer, then free the owner
void free_twice(void) {
  char *p = strdup("x");
  char *own *pp = &p;
  free(*pp);
  free(p); // double free // expect-error: double free of 'p'
}

// (b) move out through the pointer, keep using the owner
void move_then_use(void) {
  char *p = strdup("x");
  if (!p)
    return;
  char *own *pp = &p;
  sink(*pp);
  puts(p); // use after free // expect-error: use of moved value 'p'
  free(p); // double free // expect-error: use of moved value 'p'
}
