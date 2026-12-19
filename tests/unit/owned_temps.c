// An owned call result used up by an operator is a leak; an owned object
// returned must not hold borrows that die with the function.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

int first(const char *s) {
  return strdup(s)[0]; // expect-error: owned pointer returned by 'strdup' is discarded (leak)
}

int works(void) {
  return malloc(4) != NULL; // expect-error: owned pointer returned by 'malloc' is discarded (leak)
}

int works_bool(void) {
  if (malloc(4)) // expect-error: owned pointer returned by 'malloc' is discarded (leak)
    return 1;
  return 0;
}

// kept, then compared: fine
int kept(void) {
  char *p;
  if ((p = malloc(4)) == NULL)
    return 0;
  p[0] = 0;
  free(p);
  return 1;
}

struct lifetimes(a) lexer {
  const char *ref(a) src;
  size_t pos;
};

lifetimes(a) struct LT(lexer, a) *own lexer_new(const char *ref(a) src) {
  struct LT(lexer, a) *lx = malloc(sizeof *lx);
  if (!lx)
    exit(1);
  lx->src = src;
  lx->pos = 0;
  return lx;
}

lifetimes(a) struct LT(lexer, a) *own lexer_bad(const char *ref(a) src) {
  char copy[16];
  snprintf(copy, sizeof copy, "%s", src);
  struct LT(lexer, a) *lx = malloc(sizeof *lx);
  if (!lx)
    exit(1);
  lx->src = copy;
  lx->pos = 0;
  return lx; // expect-error: returning a reference to local variable 'copy'
}
