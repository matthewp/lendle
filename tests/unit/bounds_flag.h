// Checked for bounds under --bounds (bounds_flag.c), like the file
// that includes it.
#pragma once
#include <stddef.h>

static inline int last_of(const int *p, size_t n) {
  return *(p + n - 1); // expect-error: pointer arithmetic on 'p' needs a slice type
}
