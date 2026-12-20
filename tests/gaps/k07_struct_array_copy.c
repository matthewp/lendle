// k07 FIXED for a one-element array (its element is tracked: the copy
// moves it, as for a plain owned field). Arrays of more than one owner
// are still untracked (k05).
//
// k07 KNOWN (as found; variant of k05): a struct that holds an *array* of structs with owned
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
  free(a.items[0].p); // expect-error: use of moved value 'a.items[].p'
  free(b.items[0].p);     // double free (the copy took it)
  return 0;
}
