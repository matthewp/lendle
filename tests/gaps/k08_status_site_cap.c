// k08 KNOWN (README, "Status-correlated effects ... at most 255 call sites
// per function"): past the cap an on_ok / on_err effect only "may" have
// happened and no test resolves it, so correct code is rejected. Probed
// for the dangerous direction (a site number wrapping round to an earlier
// one at 256 or 512 so that the wrong status resolves it): it doesn't
// happen, the cap fails closed. A generated dispatcher or a long
// table-driven builder can reach it; splitting the function is the fix.
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

struct dyn {
  char *own bufr;
  size_t len;
};
void dyn_init(struct dyn *uninit s);
ok_if(0) int dyn_add(struct dyn *clear on_err s, const char *str);
char *own dyn_take(struct dyn *clear s);
ok_if(0) int fetch(int what, char *own *uninit on_ok out);

#define X4(x) x x x x
#define X256(x) X4(X4(X4(X4(x))))

char *own long_builder(void) {
  struct dyn d;
  dyn_init(&d);
  X256(if (dyn_add(&d, "x")) return NULL;) // known-fp: 'd.bufr' leaks
  char *own extra;
  if (fetch(1, &extra))
    return dyn_take(&d); // known-fp: 'extra' leaks
  free(extra);           // known-fp: use of uninitialized owned pointer 'extra'
  return dyn_take(&d);
}
