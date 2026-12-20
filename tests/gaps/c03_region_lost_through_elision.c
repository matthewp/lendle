// c03 (cgull trial, Lendle bug 3, soundness): a region borrow returned under
// an elided lifetime lost its region. `upper` returned cg_sprintf's result
// as a borrow of `s`, so a caller using it after cg_release wasn't caught.
// With no region open in the function, a 'region result now borrows the
// caller's region, which may only be returned as 'region. (The Book had
// exactly this helper.) `lit` has nothing to elide from at all.
#include <stddef.h>
#include "lendle.h"

region_mark size_t cg_mark(void);
region_release void cg_release(size_t mark);
char *mut(region) cg_sprintf(const char *fmt, ...);
void use(const char *s);
static char *upper(const char *s) { char *u = cg_sprintf("%s", s); return u; } // expect-error: returned borrow has lifetime 'region' but the signature promises '_'
static char *lit(void) { return cg_sprintf("x"); } // expect-error: cannot infer what the pointer returned by 'lit' points to
void f(void) {
  size_t m = cg_mark();
  char *u = upper("a");
  cg_release(m);
  use(u);
  use(lit());
}
void g(const char *in) {
  size_t m = cg_mark();
  const char *u = cg_sprintf("%s", in);
  const char *keep = u;
  cg_release(m); // expect-error: region released while 'keep' still points into it
  use(keep);
}
