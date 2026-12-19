// k07 KNOWN (variant of k05): a struct that holds an *array* of structs with owned
// fields is copied without moving them (arrays of owners aren't tracked).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

struct str { char *own p; };
struct box { struct str items[1]; };

int main(void) {
  struct box a = {{{strdup("x")}}};
  struct box b = a;       // copies the owner
  free(a.items[0].p);
  free(b.items[0].p);     // double free // known-gap: b.items[].p
  return 0;
}
