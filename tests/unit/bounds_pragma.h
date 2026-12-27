// A header with #pragma lendle bounds: its own functions are checked,
// whatever includes it (bounds_pragma.c).
#pragma once
#include <stddef.h>
#include "lendle.h"

#pragma lendle bounds

static inline int first_two(const int *p) {
  return p[0] + p[1]; // expect-error: indexing 'p' needs a slice type
}
