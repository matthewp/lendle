// h67 PARTLY FIXED (fail closed): the callee's va_arg of an owner is an
// error ([untracked-place]). Open: the caller can't know an argument in
// `...` is taken (it is lent), so the caller-side gap and leak below stay.
//
// (as found:)
// h67 HOLE: ownership through the variadic part of a call. Arguments in
// `...` can't be annotated, so a call only lends them (shared; scanf-like
// libc functions mutably, h20). Inside a variadic function, though,
// `va_arg(ap, T *)` may be stored in an `own` local and freed: the checker
// takes the declaration's word for it, as it does for no other unannotated
// pointer (a global or an unannotated field gives "cannot take ownership
// of an unannotated pointer"). So a checked `free_all(a, b, NULL)` frees
// its arguments, its checked callers still own them, and the caller that
// is *correct* (doesn't free again) is told `b` leaks.
// Rust: there are no safe variadic functions (C-variadic definitions are
// unstable and unsafe to call). The safe twin takes a Vec / array of
// owners, and passing an owner moves it: E0382 on the second use.
// Matrix: no variadic column. Missing: `...` as an argument position
// (caller side: every effect is "lent"; callee side: `va_arg` as a source
// of pointers, which should be a borrow or need `unsafe` to own).
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

// frees every argument up to a NULL
void free_all(char *own first, ...) {
  va_list ap;
  va_start(ap, first);
  free(first);
  for (;;) {
    char *own p = va_arg(ap, char *); // expect-error: lendle can't track the owned pointer read through an expression lendle doesn't follow, so it can't move it
    if (!p)
      break;
    free(p);
  }
  va_end(ap);
}

static void wrong(void) {
  char *own a = strdup("a");
  char *own b = strdup("b");
  free_all(a, b, NULL); // a is moved; b is only lent
  if (b)
    puts(b); // use after free // known-gap: use of moved value 'b'
  free(b);   // double free
}

static void right(void) {
  char *own a = strdup("a");
  char *own b = strdup("b");
  free_all(a, b, NULL);
} // known-fp: 'b' leaks

int main(int argc, char **argv) {
  (void)argv;
  if (argc == 1)
    wrong();
  else
    right();
  return 0;
}
