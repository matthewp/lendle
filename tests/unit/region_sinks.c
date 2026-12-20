// Region soundness (cgull trial, bugs 2 and 3).
//
// A ref(region) field, variable, or parameter that the callee keeps must be
// given region memory (or something that lives longer: a 'static borrow, a
// string literal, a global), never a local. A ref(region) parameter of a
// function that returns a 'region borrow is the arena the result comes
// from, so a local arena is fine there.
//
// A 'region result with no region open in the function (and no arena
// argument) borrows the caller's region: it can be returned as 'region,
// but not under an elided or named lifetime, or the caller would lose
// track of it.
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

region_mark size_t cg_mark(void);
region_release void cg_release(size_t mark);
char *mut(region) cg_sprintf(const char *fmt, ...);
void cg_set_body(const char *ref(region) body);

struct pool { char mem[64]; size_t used; };
char *mut(region) pool_alloc(const struct pool *ref(region) p, size_t n);

typedef struct { const char *ref(region) name; } pr;
pr gr;
static const char gname[] = "g";

void add_r(pr *p, const char *ref(region) name) { p->name = name; }

void sinks_ok(pr *p, const char *ref(region) mine, const char *ref(static) forever) {
  add_r(p, cg_sprintf("x"));
  add_r(p, mine);
  add_r(p, forever);
  add_r(p, "literal");
  add_r(p, gname);
  p->name = cg_sprintf("y");
  size_t m = cg_mark();
  char *s = cg_sprintf("z");
  cg_set_body(s);
  cg_release(m);
}

void sinks_bad(pr *p, const char *other) {
  char local[8] = "x";
  add_r(p, local);   // expect-error: a 'region' borrow is needed here, but this one borrows local variable 'local'
  add_r(&gr, local); // expect-error: a 'region' borrow is needed here, but this one borrows local variable 'local'
  p->name = local;   // expect-error: a 'region' borrow is needed here, but this one borrows local variable 'local'
  cg_set_body(other); // expect-error: a 'region' borrow is needed here, but this one has lifetime '_'
  char *own heap = strdup("h");
  cg_set_body(heap); // expect-error: a 'region' borrow is needed here, but this one borrows data owned by 'heap'
  free(heap);
  pr q = {local};    // expect-error: a 'region' borrow is needed here, but this one borrows local variable 'local'
  add_r(&q, "x");
}

// an arena parameter: the result borrows the local pool
void arena_ok(void) {
  struct pool pool = {{0}, 0};
  char *s = pool_alloc(&pool, 8);
  s[0] = 0;
}

// a region borrow returned through elision
static char *upper(const char *s) {
  char *u = cg_sprintf("%s", s);
  return u; // expect-error: returned borrow has lifetime 'region' but the signature promises '_'
}

static char *mut(region) upper_ok(const char *s) { return cg_sprintf("%s", s); }

lifetimes(a) static const char *ref(a) pick(const char *ref(a) s, int k) {
  if (k)
    return s;
  return cg_sprintf("x"); // expect-error: returned borrow has lifetime 'region' but the signature promises 'a'
}

static const char *ref(static) forever_bad(void) {
  return cg_sprintf("x"); // expect-error: returned borrow has lifetime 'region' but the signature promises 'static'
}

void use(const char *s);

void callers(void) {
  size_t m = cg_mark();
  char *u = upper_ok("a");
  cg_release(m); // expect-error: region released while 'u' still points into it
  use(u);
  use(upper("b"));
  use(pick("c", 1));
  use(forever_bad());
}
