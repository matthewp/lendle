// KNOWN (README: "Globals are not tracked"). Static locals behave the same.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

static const char *g_last;
static char *own g_buf;

void remember(const char *s) { g_last = s; } // a borrow escapes into a global // known-gap: escape

void remember_local(void) {
  char tmp[8] = "abc";
  g_last = tmp; // dangling after return // known-gap: storing a reference to local variable 'tmp'
}

void give_and_free(void) {
  char *p = strdup("x");
  g_buf = p; // a move into the owned global (fixed with f14)
  free(p);   // g_buf dangles // expect-error: use of moved value 'p'
}

void free_twice(void) {
  free(g_buf);
  free(g_buf); // known-gap: double free of 'g_buf'
}

const char *previous(const char *s) {
  static const char *last; // static local: same as a global
  const char *prev = last;
  last = s; // known-gap: escape
  return prev ? prev : s;
}
