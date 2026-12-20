// h46 HOLE: converting a function to a function pointer type compares own,
// mut, drop, uninit, clear and on_ok/on_err, but not what makes a function
// a region function: region_mark / region_release on the declaration, and
// a ref(region) parameter the callee keeps. Through the pointer the release
// is an ordinary call and the sink an ordinary borrow.
// Rust: fn(&mut Person<'r>, &'r str) doesn't coerce to
// for<'a> fn(&mut Person<'r>, &'a str); a release is `drop(arena)`, which
// no function pointer hides.
// FIXED (restructure): the conversion compares region_mark/region_release
// and kept 'region parameters too.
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

void set_name(person *p, const char *ref(region) s) { p->name = s; }

struct ops {
  void (*reset)(size_t mark);                // loses region_release
  void (*name)(person *p, const char *s);    // loses ref(region) on s
};
static const struct ops ops = {cg_release, set_name}; // expect-error: it releases regions (region_release) // expect-error: parameter 2 needs region memory ('region) in the function but not in the pointer type

void released_through_pointer(void) {
  size_t m = cg_mark();
  char *s = cg_strdup("ada");
  ops.reset(m); // the region is gone; lendle still has it open
  puts(s);      // use after free (the conversion above is rejected)
  cg_release(m);
}

void kept_through_pointer(person *p) {
  char buf[8] = "bob";
  ops.name(p, buf); // (the conversion above is rejected)
} // p->name points into a dead frame

int main(int argc, char **argv) {
  (void)argv;
  size_t m = cg_mark();
  if (argc == 1) {
    released_through_pointer();
  } else {
    person p = {NULL};
    kept_through_pointer(&p);
    puts(p.name); // stack use after return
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
