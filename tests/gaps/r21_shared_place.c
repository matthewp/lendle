// r21 (third trial): a local pointer set from a place behind a shared
// borrow is a shared borrow too. A buffer's entry arrays
// (`entry *ref(_) entries`, then `&entries[i]`) and cursors read
// out of a `T *ref(a) *` slot were inferred mutable from their declared
// type, so reading through them was "cannot borrow as mutable: it is a
// shared reference".
#include <stddef.h>
#include "lendle.h"

// (not a bounds test: its indexing and pointer arithmetic go unchecked)
#pragma lendle no_bounds

struct ent { int x; };

int sum_addr(struct ent *ref(_) es, int n) {
  int t = 0;
  for (int i = 0; i < n; i++) {
    struct ent *e = &es[i];
    t += e->x;
  }
  return t;
}

int sum_member(struct ent *ref(_) es) {
  int *px = &es->x;
  return *px;
}

int peek(unsigned char *ref(_) *pp) {
  unsigned char *p = *pp;
  unsigned char *q = pp[0];
  return p[0] + q[1];
}

// still rejected: writing through a pointer derived from a shared one
void poke(struct ent *ref(_) es) {
  struct ent *e = &es[0];
  e->x = 1; // expect-error: cannot assign through shared reference 'e->x'
}
