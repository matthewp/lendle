// A header with #pragma lendle no_bounds: its own functions aren't
// checked for bounds, whatever includes it (bounds_pragma.c).
#pragma once
#include <stddef.h>
#include "lendle.h"

#pragma lendle no_bounds

static inline int first_two(const int *p) {
  return p[0] + p[1];
}
