// c13 (found while fixing c12, still open): a borrow handed back through an
// out-parameter (`T *ref(a) *out`) carries nothing to the caller's
// pointer: after `get(&s, b)`, s doesn't borrow b, so freeing b (or
// releasing the region the callee's value lives in) while s is still used
// isn't caught. Inside the callee `*out = s` is checked against 'a; the
// caller side isn't. Rust: fn get<'a>(out: &mut &'a str, s: &'a str).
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
  free(b); // known-gap: cannot free 'b' because it is borrowed
  use(s);
}

typedef struct { const char *ref(region) name; } pr;
void get_name(const char *ref(region) *out, const pr *p) { *out = p->name; }

void region(void) {
  size_t m = cg_mark();
  pr x = {cg_sprintf("a")};
  const char *s = NULL;
  get_name(&s, &x);
  cg_release(m); // known-gap: region released while 's' still points into it
  use(s);
}
