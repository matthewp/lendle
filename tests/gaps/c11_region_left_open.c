// c11 (cgull trial, false positive 6, still open): a region left open on
// purpose. In cgull skipping cg_release is safe (the memory stays until a
// later release or the end of the connection), but lendle requires the
// open regions to agree at every join and none to be open at return, as
// for a scope. In cgull: 1 site, the fixture's "churn N leak" test, in an
// unsafe block. Low priority: a region that may stay open would need a
// different kind of mark.
#include <stddef.h>
#include <stdbool.h>
#include "lendle.h"

region_mark size_t cg_mark(void);
region_release void cg_release(size_t mark);
char *mut(region) cg_sprintf(const char *fmt, ...);
void use(const char *s);

void churn(int n, bool keep) {
  for (int i = 0; i < n; i++) {
    size_t mark = cg_mark();
    use(cg_sprintf("%d", i));
    if (!keep) // known-fp: open regions differ
      cg_release(mark);
  }
}
