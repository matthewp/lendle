// KNOWN (README: "No unions").
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

union ptr_or_int {
  char *own p;
  uintptr_t bits;
};

void launder(void) {
  union ptr_or_int u;
  u.p = strdup("x");
  free(u.p);
  free((void *)u.bits); // double free through the other member // known-gap: double free
}
