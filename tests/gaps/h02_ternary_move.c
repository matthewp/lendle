// Moving or freeing an owner through ?: does not move it.
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

void sink(char *own p) { free(p); }

// (a) free(c ? p : q): neither is marked freed
void free_one(int c) {
  char *p = strdup("p");
  char *q = strdup("q");
  free(c ? p : q);
  free(p); // double free when c // known-gap: double free of 'p'
  free(q); // double free when !c // known-gap: double free of 'q'
}

// (b) conditional transfer into a second owner
void maybe_transfer(int c) {
  char *p = strdup("p");
  char *own taken = c ? p : NULL;
  free(taken);
  free(p); // double free when c // known-gap: double free of 'p'
}

// (c) the same through an own parameter
void maybe_sink(int c) {
  char *p = strdup("p");
  char *q = strdup("q");
  sink(c ? p : q);
  sink(p); // known-gap: use of moved value 'p'
  sink(q); // known-gap: use of moved value 'q'
}
