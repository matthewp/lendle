// h43 HOLE: a ref(region) parameter of a function that also returns region
// memory is taken to be "the arena the result comes from", so a local or a
// heap buffer is accepted for it. But the callee may keep it like any other
// ref(region) parameter (the body check allows `p->name = s`), and then the
// struct holds a pointer that isn't region memory at all.
// Rust: fn set_name<'r>(p: &mut Person<'r>, s: &'r str) -> &'r str needs
// s to live for 'r whatever the function returns.
// FIXED (restructure): a 'region parameter is the arena only when it is a
// borrow of a struct that holds no region memory (struct arena *ref(region)
// a); then callers may pass a local one and the body may not keep it.
// Anything else (this string) is region memory: callers must pass it.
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

// keeps s, and returns a region copy of the old name
char *mut(region) rename_to(person *p, const char *ref(region) s) {
  char *old = cg_strdup(p->name ? p->name : "");
  p->name = s; // accepted: s is 'region
  return old;
}

// a sink that returns nothing is checked: this is the c02 fix
void set_name(person *p, const char *ref(region) s) { p->name = s; }

void stack_name(person *p) {
  char buf[8] = "bob";
  puts(rename_to(p, buf)); // expect-error: a 'region' borrow is needed here, but this one borrows local variable 'buf'
} // p->name points into a dead frame

void heap_name(person *p) {
  char *own h = strdup("carol");
  if (!h)
    return;
  puts(rename_to(p, h)); // expect-error: a 'region' borrow is needed here
  free(h); // p->name dangles
}

void checked(person *p) {
  char buf[8] = "dave";
  set_name(p, buf); // expect-error: a 'region' borrow is needed here, but this one borrows local variable 'buf', which doesn't live as long as the region
}

int main(int argc, char **argv) {
  (void)argv;
  size_t m = cg_mark();
  person p = {NULL};
  if (argc == 1)
    stack_name(&p);
  else
    heap_name(&p);
  puts(p.name); // stack use after return / heap use after free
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
