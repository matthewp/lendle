// Freeing a struct checks its direct owned fields, but not owned fields of
// a struct nested inside it.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

struct box {
  char *own data;
};
struct outer {
  struct box in;
  int k;
};
struct flat {
  char *own data;
  int k;
};

// leaks o->in.data: no diagnostic
void drop_outer(struct outer *own o) { free(o); } // expect-error: freeing 'o' leaks 'o->in.data', which it owns

// for comparison, the flat version is rejected (BUG_FLAT):
//   error: freeing 'f' leaks 'f->data', which it owns
#ifdef BUG_FLAT
void drop_flat(struct flat *own f) { free(f); } // expect-error(BUG_FLAT): freeing 'f' leaks 'f->data', which it owns
#endif
