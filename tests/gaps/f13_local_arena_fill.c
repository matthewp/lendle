// f13 FALSE POSITIVE: an arena that lives in a local (main's frame, a
// request context) passed to a function that fills an out-parameter or a
// struct from it. Since c02 a ref(region) parameter is "the arena" only
// when the function *returns* region memory; otherwise it is a kept
// pointer and a local is refused. A function that hands its allocation
// back through an out-parameter or a struct field is taken for a sink.
// Rust: fn label<'r>(a: &'r Arena, out: &mut &'r str) is fine with a local
// arena, as long as `out` doesn't outlive it.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

struct arena {
  char *own base;
  size_t used, cap;
};
region_mark size_t arena_mark(const struct arena *a);
region_release void arena_release(const struct arena *a, size_t mark);
char *mut(region) arena_strdup(const struct arena *ref(region) a, const char *s);

typedef struct {
  const char *ref(region) name;
} person;

// result through the return value: accepted with a local arena
const char *ref(region) label(const struct arena *ref(region) a, int id) {
  return arena_strdup(a, id ? "user" : "root");
}
// the same result through an out-parameter, or into a struct
void label_out(const struct arena *ref(region) a, int id, const char *ref(region) *uninit out) {
  *out = arena_strdup(a, id ? "user" : "root");
}
void person_fill(const struct arena *ref(region) a, person *p) { p->name = arena_strdup(a, "ada"); }

int main(void) {
  struct arena a = {malloc(256), 0, 256};
  if (!a.base)
    return 1;
  size_t m = arena_mark(&a);
  puts(label(&a, 0));
  const char *s;
  label_out(&a, 1, &s); // known-fp: a 'region' borrow is needed here, but this one borrows local variable 'a'
  puts(s);
  person p = {NULL};
  person_fill(&a, &p); // known-fp: a 'region' borrow is needed here, but this one borrows local variable 'a'
  puts(p.name);
  arena_release(&a, m);
  free(a.base);
  return 0;
}

// --- the arena (trusted)
unsafe region_mark size_t arena_mark(const struct arena *a) { return a->used; }
unsafe region_release void arena_release(const struct arena *a, size_t mark) { ((struct arena *)a)->used = mark; }
unsafe char *mut(region) arena_strdup(const struct arena *ref(region) a, const char *s) {
  struct arena *w = (struct arena *)a;
  size_t n = strlen(s) + 1;
  if (w->used + n > w->cap)
    abort();
  char *p = memcpy(w->base + w->used, s, n);
  w->used += n;
  return p;
}
