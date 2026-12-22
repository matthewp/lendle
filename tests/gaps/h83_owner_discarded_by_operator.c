// h83 FIXED: the left operand of a comma, and the operand of `!`, are
// discarded values: an owned call result there leaks.
//
// h83 HOLE (silent; a bug in existing logic, new forms of h26): an owned
// call result on the left of a comma, or under `!`, is dropped without a
// diagnostic. Found while checking that a raw store "moves nothing":
// `l->tail = mk()` is refused ("owned pointer returned by 'mk' is
// discarded (leak)"), `l->tail = (mk(), l->tail)` is not.
//
//   (a) the left side of a comma, in an initializer:  int x = (mk(), 3);
//   (b) ...as a statement:                             mk(), count++;
//   (c) ...in a for loop's increment:                  for (...; mk(), i++)
//   (d) ...inside `?:`:                                c ? (mk(), 1) : 0
//   (e) under logical not:                             if (!mk()) ...
// h26 closed the same thing for `strdup(s)[0]`, `malloc(16) == NULL` and
// `sb_new(s)->len`; `(void)mk();`, `mk() != NULL` and `if (mk())` are
// reported too.
//
// Rust: a temporary is dropped at the end of its statement, so there is
// no leak to reject; the twin shows the value is freed. For lendle the
// rule is its own ("an owned call result must be kept, passed on or
// freed"), and these are spellings it misses.
// Matrix: value source has `comma` (the value is the RIGHT side) and the
// owned-temporary rows have index, deref, compare and field. Missing: an
// owned temporary as the discarded operand (comma's left side) and as
// the operand of `!`.
// Cause: tool/Frontend.cpp marks a call LENDLE_F_DISCARDED when it is an
// expression statement or under a (void) cast (about lines 1303 and
// 1416), and core/analyze.c call() reports OwnTempDiscarded from that
// flag; the operators h26 added report it themselves. A comma's left
// operand and the operand of `!` get neither.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

static int made;
static char *own mk(void) {
  made++;
  return strdup("x");
}

static int in_initializer(void) {
  int x = (mk(), 3); // expect-error: owned pointer returned by 'mk' is discarded (leak)
  return x;
}
static void as_statement(void) {
  mk(), made++; // expect-error: owned pointer returned by 'mk' is discarded (leak)
}
static int in_for(int n) {
  int i;
  for (i = 0; i < n; mk(), i++) // expect-error: owned pointer returned by 'mk' is discarded (leak)
    ;
  return i;
}
static int in_conditional(int c) {
  return c ? (mk(), 1) : 0; // expect-error: owned pointer returned by 'mk' is discarded (leak)
}
static int under_not(void) {
  if (!mk()) // expect-error: owned pointer returned by 'mk' is discarded (leak)
    return 0;
  return 1;
}

// for contrast: reported
static int compared(void) {
  (void)mk(); // expect-error: owned pointer returned by 'mk' is discarded (leak)
  return mk() != NULL; // expect-error: owned pointer returned by 'mk' is discarded (leak)
}

int main(int argc, char **argv) {
  (void)argv;
  int r = 0;
  switch (argc) {
  case 1: r = in_initializer(); break;
  case 2: as_statement(); break;
  case 3: r = in_for(2); break;
  case 4: r = in_conditional(1); break;
  case 5: r = under_not(); break;
  default: r = compared(); break;
  }
  printf("%d %d\n", r, made);
  return 0;
}
