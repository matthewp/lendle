// d02 BY DESIGN: a struct with an owned field passed by value is moved into the
// callee, which then has to free it. Read-only helpers that take a small struct
// by value (common in C) are reported as leaking it.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

struct str { char *own p; size_t n; };

static size_t str_len(struct str s) { return s.n; }                 // reported: 's.p' leaks // expect-error: owned parameter 's.p' leaks
static void str_print(struct str s) { fwrite(s.p, 1, s.n, stdout); } // reported // expect-error: owned parameter 's.p' leaks

int main(void) {
  struct str s = {strdup("hello\n"), 6};
  if (!s.p)
    return 1;
  size_t n = str_len(s); // and the caller has lost s here
  str_print(s); // expect-error: use of moved value 's.p'
  free(s.p); // expect-error: use of moved value 's.p'
  return n == 6 ? 0 : 1;
}
