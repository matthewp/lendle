// A header that opts out of checking as a whole (see unsafe_levels.c).
#pragma once
#include <stdlib.h>
#include <string.h>
#include "lendle.h"
#pragma lendle unsafe(file)
// ...and says its functions only borrow the pointers they are given
// (without this, lib_pick may keep them: may_keep.c)
#pragma lendle borrows

static inline char *own lib_dup(const char *s) {
  char *p = strdup(s);
  if (!p)
    exit(1);
  return p;
}

static inline char *lib_pick(char *a, char *b) { return a[0] < b[0] ? a : b; }

static inline void lib_bad(void) {
  char *p = malloc(1);
  free(p);
  free(p); // not reported: the file is unchecked
}
