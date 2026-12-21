// h67 FIXED (fail closed): the callee's va_arg of an owner is an error
// ([untracked-place]), and so is passing an owner in the `...` of a
// function that isn't known to only lend it ([untracked-effect]; libc and
// printf- or scanf-style format functions lend). What the caller's
// variable holds afterwards is unknown, so nothing follows on: no leak in
// the correct caller, no second error in the wrong one.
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
  free_all(a, b, NULL); // a is moved; b may be // expect-error: lendle can't tell whether 'free_all' takes the owner passed in its '...' ('b'
  if (b)
    puts(b); // use after free (reported at the call)
  free(b);   // double free
}

static void right(void) {
  char *own a = strdup("a");
  char *own b = strdup("b");
  free_all(a, b, NULL); // expect-error: lendle can't tell whether 'free_all' takes the owner passed in its '...' ('b'
}

int main(int argc, char **argv) {
  (void)argv;
  if (argc == 1)
    wrong();
  else
    right();
  return 0;
}
