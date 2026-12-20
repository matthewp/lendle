// f15 FALSE POSITIVE (usability): `unsafe` can't be wrapped in a project's
// own macro. The README says a library header can wrap the annotations
// (cgull's CG_REGION, curl's CURL_OWN), and that works for the type
// annotations, but `unsafe` is found by its spelling in the source text at
// the pragma's location: through `#define MY_UNSAFE unsafe` it "applies to
// nothing" (a warning) and the block or function is checked after all. A
// codebase that must compile without lendle.h on some platforms has to
// spell the bare word `unsafe`.
// Rust: macro_rules! can expand to an unsafe block.
// FIXED (restructure): the pragma handler notes the name of the macro that
// expanded to it.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

#define MY_UNSAFE unsafe

// interior mutability: a counter behind a const pointer
struct stats {
  int hits;
};
void hit(const struct stats *s) {
  MY_UNSAFE { ((struct stats *)s)->hits++; }
}

int main(void) {
  struct stats s = {0};
  hit(&s);
  printf("%d\n", s.hits);
  return 0;
}
