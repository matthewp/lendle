// r23 (third trial): a header annotates its prototypes, and its .c file's
// definitions are plain C. A plain `ent *e` parameter, where ent has
// lifetimes, got elided lifetime arguments, and those counted as an
// annotation of the slot: the header's `LT(ent, a)` was a "redeclared
// with a different contract" and the body was checked against the
// elided one ("stored borrow has lifetime 'a' but the field needs '_'").
// Elided arguments don't annotate anything now.
#include "r23_elided_struct_args.h"

// (not a bounds test: its indexing and pointer arithmetic go unchecked)
#pragma lendle no_bounds

void fill(const char *src, ent *e) {
  e->s = src;
  e->n = 1;
}

int count(ent *es, int n) {
  int t = 0;
  for (int i = 0; i < n; i++) t += es[i].n;
  return t;
}
