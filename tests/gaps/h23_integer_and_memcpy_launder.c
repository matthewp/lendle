// A pointer kept in an integer variable, or copied with memcpy, carries
// nothing. (A cast chain in one expression, (char *)(uintptr_t)p, is
// tracked; going through a variable is not.)
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

struct box {
  char *own data;
};

// (a) alias through an integer variable
void int_alias(void) {
  char *p = strdup("x");
  if (!p)
    return;
  uintptr_t u = (uintptr_t)p;
  free(p); // known-gap: cannot free 'p' because it is borrowed
  char *q = (char *)u;
  q[0] = 'y'; // use after free
}

// (b) second owner through an integer variable
void int_owner(void) {
  char *p = strdup("x");
  uintptr_t u = (uintptr_t)p;
  free(p);
  free((void *)u); // double free // known-gap: double free
}

// (c) memcpy of a pointer
void memcpy_alias(void) {
  char *p = strdup("x");
  if (!p)
    return;
  char *q = NULL;
  memcpy(&q, &p, sizeof p);
  free(p); // known-gap: cannot free 'p' because it is borrowed
  if (q)
    q[0] = 'y'; // use after free
}

// (d) memcpy of a struct with an owned field
void memcpy_struct(void) {
  struct box a = {strdup("x")};
  struct box b = {NULL};
  memcpy(&b, &a, sizeof a);
  free(a.data);
  free(b.data); // double free // known-gap: double free of 'b.data'
}
