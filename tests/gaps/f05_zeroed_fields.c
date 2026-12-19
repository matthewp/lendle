// f05 FALSE POSITIVE: memory zeroed with memset or calloc. Its owned fields are
// null, but lendle takes them as holding values (memset) or as uninitialized (calloc).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

struct pair { char *own a; char *own b; };

// (a) memset to zero, then fill in
static void zero_then_set(void) {
  struct pair p;
  memset(&p, 0, sizeof p);
  p.a = strdup("a"); // reported: assigning to 'p.a' leaks the owned pointer it held // known-fp: assigning to 'p.a' leaks the owned pointer it held
  free(p.a);
  free(p.b);
}

// (b) calloc + goto fail: freeing the fields that are still null
static struct pair *own pair_new(const char *x, const char *y) {
  struct pair *own p = calloc(1, sizeof *p);
  if (!p)
    return NULL;
  p->a = strdup(x);
  if (!p->a)
    goto fail;
  p->b = strdup(y);
  if (!p->b)
    goto fail;
  return p;
fail:
  free(p->a);
  free(p->b); // reported: use of uninitialized owned pointer 'p->b' // known-fp: use of uninitialized owned pointer 'p->b'
  free(p);
  return NULL;
}

int main(void) {
  zero_then_set();
  struct pair *own p = pair_new("x", "y");
  if (!p)
    return 1;
  free(p->a);
  free(p->b);
  free(p);
  return 0;
}
