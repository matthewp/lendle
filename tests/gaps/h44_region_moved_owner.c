// h44 HOLE: an owned struct that holds memory of a region opened in this
// function is moved where the caller can see it (an owned field of a
// parameter, an owned out-parameter) before the release. The move ends the
// local's life, so the release check has no live variable to blame, and the
// "storing memory from a region opened in this function" check looks at
// region pointers stored directly, not at what a moved owner carries.
// Rust: Box<Person<'r>> still has 'r; the box can't outlive the arena.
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
typedef struct {
  person *own boss;
} team;

void set_boss(team *t) {
  size_t m = cg_mark();
  person *own p = malloc(sizeof *p);
  if (p) {
    p->name = cg_strdup("ada");
    free(t->boss);
    t->boss = p; // expect-error: storing memory from a region opened in this function where the caller can see it
  }
  cg_release(m);
}

void new_person(person *own *uninit out) {
  size_t m = cg_mark();
  person *own p = malloc(sizeof *p);
  if (p)
    p->name = cg_strdup("bob");
  *out = p; // expect-error: storing memory from a region opened in this function where the caller can see it
  cg_release(m);
}

// the direct store is caught
void set_name(person *p) {
  size_t m = cg_mark();
  p->name = cg_strdup("eve"); // expect-error: storing memory from a region opened in this function where the caller can see it
  cg_release(m);
}

int main(int argc, char **argv) {
  (void)argv;
  size_t m = cg_mark();
  if (argc == 1) {
    team t = {NULL};
    set_boss(&t);
    if (t.boss)
      puts(t.boss->name); // use after free
    free(t.boss);
  } else {
    person *own p;
    new_person(&p);
    if (p)
      puts(p->name); // use after free
    free(p);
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
