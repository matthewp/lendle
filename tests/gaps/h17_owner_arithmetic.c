// An owner changed in place with ++ or += still counts as the owner, so
// free() gets a pointer into the middle of the block. (free(p + 1) and
// char *own q = p + 1 are rejected; p++ and p += n are not.)
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

// (not a bounds test: its indexing and pointer arithmetic go unchecked)
#pragma lendle no_bounds

// (a) the "skip leading spaces, then free" bug
void trim_and_free(void) {
  char *p = strdup("  x");
  if (!p)
    return;
  while (*p == ' ')
    p++; // expect-error: cannot advance owned pointer 'p'
  puts(p);
  free(p); // not the pointer malloc returned
}

// (b)
void advance_and_free(void) {
  char *p = malloc(16);
  if (!p)
    return;
  p += 4; // expect-error: cannot advance owned pointer 'p'
  free(p);
}
