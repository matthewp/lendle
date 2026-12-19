// The three ways out of checking: a whole file (unsafe_lib.h), a function,
// and a block. `unchecked` is the old name of `unsafe`.
#include <stdlib.h>
#include <string.h>
#include "lendle.h"
#include "unsafe_lib.h"

// An unsafe function: its body isn't checked, and its signature is
// trusted as written, so the several-inputs rule doesn't apply either.
unsafe char *pick(char *a, char *b, int first) {
  char *p = malloc(4);
  free(p);
  free(p); // not reported: the body is unchecked
  return first ? a : b;
}

static unsafe void scribble(const char *s) {
  ((char *)s)[0] = 'x';
}

// Callers need nothing special, and are still checked.
void use_pick(void) {
  char *a = strdup("a"), *b = strdup("b");
  if (!a || !b)
    exit(1);
  char *p = pick(a, b, 1);
  free(a); // expect-error: cannot free 'a' because it is borrowed
  scribble(p);
  free(b);
}

// An unsafe block: no diagnostics inside, but its effects still count.
void block(void) {
  char *p = malloc(4);
  unsafe {
    char *q = p;
    free(p);
    q[0] = 1; // use after free: not reported inside the block
  }
  free(p); // expect-error: double free of 'p'
}

void old_name(void) {
  char *p = malloc(4);
  unchecked {
    free(p);
    free(p);
  }
}

// The file-level opt-out covers only that file: its declarations are
// trusted (lib_pick has several inputs), its bodies aren't checked, and
// what a caller does with the results is.
void use_lib(void) {
  char *a = lib_dup("a"), *b = lib_dup("b");
  char *p = lib_pick(a, b);
  lib_bad();
  free(b); // expect-error: cannot free 'b' because it is borrowed
  p[0] = 'x';
  free(a);
}

// unsafe before a declaration that isn't a function marks nothing, and
// doesn't leak onto the next function.
unsafe int counter;

void after_all(void) {
  char *p = malloc(1);
  (void)p;
} // expect-error: 'p' leaks
