// h62 HOLE (in the h43 / f13 fix): a `ref(region)` parameter is an arena
// when its struct type holds no region memory, so callers may pass a local
// one, and in exchange the body "may keep what it allocates, not the arena
// itself". Only the pointer itself is refused (`h->a = a`: "'a' is an
// arena"). Anything reached *through* it is taken for region memory and
// may be kept: a pointer into the struct (`cfg->name`, `&cfg->verbose`),
// a pointer field's value (`a->base`), the result of a call given it, in a
// `ref(region)` field, a `ref(region)` global or a sink's argument. So any
// struct without region fields can be passed from the stack or the heap
// to a function that keeps pointers into it.
// The rule is by type, so this needs no arena: `const struct config
// *ref(region) cfg` is a natural way to say "cfg lives in the region".
// Rust: fn set<'r>(p: &mut Person<'r>, cfg: &'r Config) needs cfg to live
// for 'r at every call: E0597 for a local.
// Matrix: no cell for the arena rule. Missing row: "arena parameter kept"
// x what is kept (itself, an interior pointer, a field's value, a call
// result) x where (field, global, sink argument, result).
// FIXED: the body may keep nothing inside an arena parameter either: a
// field's address, an array field, a pointer read out of it (what an
// owned field points to), whether stored in a field, a global, a local
// that is kept, or given to a sink. All borrow the arena's storage, which
// callers may own as a local. What is allocated from the arena (a 'region
// result of a call given it, f13) is region memory and may be kept, so the
// callers below stay correct: the callees that kept pointers are rejected.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

region_mark size_t cg_mark(void);
region_release void cg_release(size_t mark);
char *mut(region) cg_strdup(const char *s);

typedef struct {
  const char *ref(region) name;
  const int *ref(region) verbose;
} person;

struct config { // no region memory in it: an "arena" by the type rule
  char name[16];
  int verbose;
  char *own motd;
};

static const char *ref(region) last_name;

// the pointer itself is refused...
struct holder {
  const struct config *ref(region) cfg;
};
void keep_config(struct holder *h, const struct config *ref(region) cfg) {
  h->cfg = cfg; // expect-error: 'cfg' is an arena
}

// ...but pointers into it are kept without a word
void person_from(person *p, const struct config *ref(region) cfg) {
  p->name = cfg->name;        // expect-error: 'cfg' is an arena
  p->verbose = &cfg->verbose; // expect-error: 'cfg' is an arena
}
void person_motd(person *p, const struct config *ref(region) cfg) {
  p->name = cfg->motd; // the owned buffer it points to // expect-error: 'cfg' is an arena
}
void remember(const struct config *ref(region) cfg) {
  last_name = cfg->name; // expect-error: 'cfg' is an arena
}
void set_name(person *p, const char *ref(region) s) { p->name = s; }
void person_via_sink(person *p, const struct config *ref(region) cfg) {
  set_name(p, cfg->name); // expect-error: 'cfg' is an arena
}

// callers: a local or heap config is accepted, because it is "an arena"
void from_stack(person *p) {
  struct config cfg = {"stack", 1, NULL};
  person_from(p, &cfg);
} // p->name and p->verbose point into a dead frame

void from_heap(person *p) {
  struct config *own cfg = calloc(1, sizeof *cfg);
  if (!cfg)
    return;
  strcpy(cfg->name, "heap");
  person_via_sink(p, cfg);
  free(cfg); // p->name dangles
}

void from_motd(person *p) {
  struct config cfg = {"x", 0, strdup("message of the day")};
  person_motd(p, &cfg);
  free(cfg.motd); // p->name dangles
}

void into_global(void) {
  struct config cfg = {"global", 0, NULL};
  remember(&cfg);
} // last_name points into a dead frame

int main(int argc, char **argv) {
  (void)argv;
  if (argc > 3) {
    into_global();
    puts(last_name); // stack use after return
    return 0;
  }
  size_t m = cg_mark();
  person p = {cg_strdup("nobody"), NULL};
  switch (argc) {
  case 1: from_stack(&p); break;
  case 2: from_heap(&p); break;
  default: from_motd(&p); break;
  }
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
