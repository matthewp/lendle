// h45 HOLE: region memory stored into a ref(a) field through a call. The
// direct store `v->p = cg_strdup(..)` is an error ("stored borrow has
// lifetime 'region' but the field needs 'a'"), but handing the same value
// to a setter is not: since c13 a call that may store a borrow into a
// struct the caller can see is checked like a store, with region loans
// left out ("checked by the region rules already"), and the region rules
// only look at ref(region) destinations.
// Rust: view_set(v, arena.strdup(..)) needs the arena to outlive 'a.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

region_mark size_t cg_mark(void);
region_release void cg_release(size_t mark);
char *mut(region) cg_strdup(const char *s);

struct lifetimes(a) view {
  const char *ref(a) p;
  size_t n;
};

lifetimes(a) void view_set(struct LT(view, a) *v, const char *ref(a) s) {
  v->p = s;
  v->n = strlen(s);
}

// a region opened here: the caller's view outlives it
lifetimes(a) void scratch_view(struct LT(view, a) *v) {
  size_t m = cg_mark();
  view_set(v, cg_strdup("scratch")); // expect-error: storing memory from a region opened in this function where the caller can see it
  cg_release(m);
}

// no region opened: 'region and 'a are unrelated lifetimes
lifetimes(a) void region_view(struct LT(view, a) *v) {
  view_set(v, cg_strdup("outer")); // expect-error: stored borrow has lifetime 'region' but the field needs 'a'
}

// the direct stores are caught
lifetimes(a) void direct(struct LT(view, a) *v) {
  v->p = cg_strdup("x"); // expect-error: stored borrow has lifetime 'region' but the field needs 'a'
}

int main(int argc, char **argv) {
  (void)argv;
  struct view v = {NULL, 0};
  if (argc == 1) {
    scratch_view(&v);
  } else {
    size_t m = cg_mark();
    region_view(&v);
    cg_release(m);
  }
  puts(v.p); // use after free
  return 0;
}

// --- a tiny region allocator so the case runs (trusted: bodies not checked)
static char *blocks[64];
static size_t nblocks;
unsafe region_mark size_t cg_mark(void) { return nblocks; }
unsafe region_release void cg_release(size_t mark) {
  while (nblocks > mark)
    free(blocks[--nblocks]);
}
unsafe char *mut(region) cg_strdup(const char *s) {
  char *p = strdup(s);
  if (!p || nblocks == 64)
    abort();
  blocks[nblocks++] = p;
  return p;
}
