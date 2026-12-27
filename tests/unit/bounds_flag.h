// #pragma lendle bounds: checked under --no-bounds (bounds_flag.c), like
// every file is by default.
#pragma once
#include <stddef.h>
#include "lendle.h"

#pragma lendle bounds

static inline int last_of(const int *p, size_t n) {
  return *(p + n - 1); // expect-error: pointer arithmetic on 'p' needs a slice type
}
