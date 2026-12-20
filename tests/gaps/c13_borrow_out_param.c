// c13 (found while fixing c12, fixed): a borrow handed back through an
// out-parameter (`T *ref(a) *out`) carried nothing to the caller's
// pointer: after `get(&s, b)`, s didn't borrow b, so freeing b (or
// releasing the region the callee's value lives in) while s was still
// used wasn't caught, and inside the callee `*out = s` wasn't checked
// against 'a either. Now the caller's s takes the loans of the arguments
// under 'a (under 'region, the current region), and the callee's store is
// checked. Rust: fn get<'a>(out: &mut &'a str, s: &'a str).
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

region_mark size_t cg_mark(void);
region_release void cg_release(size_t mark);
char *mut(region) cg_sprintf(const char *fmt, ...);
void use(const char *s);

lifetimes(a) void get(const char *ref(a) *out, const char *ref(a) s) { *out = s; }

void heap(void) {
  char *own b = strdup("x");
  const char *s = NULL;
  get(&s, b);
  free(b); // expect-error: cannot free 'b' because it is borrowed
  use(s);
}

typedef struct { const char *ref(region) name; } pr;
void get_name(const char *ref(region) *out, const pr *p) { *out = p->name; }

void region(void) {
  size_t m = cg_mark();
  pr x = {cg_sprintf("a")};
  const char *s = NULL;
  get_name(&s, &x);
  cg_release(m); // expect-error: region released while 's' still points into it
  use(s);
}
