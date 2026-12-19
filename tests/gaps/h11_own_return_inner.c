// Returning (or passing on) an owned pointer does not check the borrows
// stored inside what it points to.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

struct lifetimes(a) lexer {
  const char *ref(a) src;
  size_t pos;
};

// (a) a heap object that points at a local buffer is returned
lifetimes(a) struct LT(lexer, a) *own lexer_new(const char *ref(a) src) {
  char copy[64];
  snprintf(copy, sizeof copy, "%s", src);
  struct LT(lexer, a) *lx = malloc(sizeof *lx);
  if (!lx)
    exit(1);
  lx->src = copy; // local
  lx->pos = 0;
  return lx; // expect-error: returning a reference to local variable 'copy'
}
