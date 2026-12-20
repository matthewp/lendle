// h42 HOLE: a callee that allocates from the ambient region and stores the
// result in a struct it was lent. The callee's 'region is the caller's
// current region, so after the call the struct may hold memory of the
// innermost open region. Lendle only lets region memory the call was *given*
// flow into its struct arguments (set_name(&x, cg_sprintf(..))), so a
// callee that allocates by itself is invisible: the release check and the
// "storing memory from a region opened in this function" check both miss it.
// Rust: fn person_set<'r>(p: &mut Person<'r>, arena: &'r Arena, ..) ties
// the struct to the arena; the arena can't be reset while the struct lives.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

region_mark size_t cg_mark(void);
region_release void cg_release(size_t mark);
char *mut(region) cg_strdup(const char *s);

typedef struct {
  const char *ref(region) name;
} person;

// fine on its own: the memory comes from the caller's current region
void person_set(person *p, const char *first) { p->name = cg_strdup(first); }

// (a) a local struct outlives the region the callee allocated in
void local_outlives(void) {
  person x = {NULL};
  size_t m = cg_mark();
  person_set(&x, "ada");
  cg_release(m); // expect-error: region released while 'x' still points into it
  puts(x.name);  // use after free
}

// (b) the caller's struct gets memory of a region opened and released here
void fill_scratch(person *p) {
  size_t m = cg_mark();
  person_set(p, "bob"); // expect-error: storing memory from a region opened in this function where the caller can see it
  cg_release(m);
}

int main(int argc, char **argv) {
  (void)argv;
  size_t m = cg_mark();
  if (argc == 1) {
    local_outlives();
  } else {
    person p = {NULL};
    fill_scratch(&p);
    puts(p.name); // use after free
  }
  cg_release(m);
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
