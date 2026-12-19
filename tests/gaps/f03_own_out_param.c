// FALSE POSITIVE: initializing an owned out-parameter. *out is assumed to
// hold a value already, so the store is "a leak"; and nested fields of a
// fresh malloc are not treated as uninitialized the way direct fields are.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

struct box {
  char *own data;
};
struct outer {
  struct box in;
};

void make(char *own *out) {
  *out = strdup("x"); // error: assigning to '*out' leaks the owned pointer it held // known-fp: assigning to '*out' leaks the owned pointer it held
}

struct outer *own outer_new(void) {
  struct outer *o = malloc(sizeof *o);
  if (!o)
    exit(1);
  o->in.data = strdup("x"); // error: assigning to 'o->in.data' leaks ... // known-fp: assigning to 'o->in.data' leaks the owned pointer it held
  return o;
}
