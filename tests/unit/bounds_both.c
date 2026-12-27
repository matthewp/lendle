// A file with both #pragma lendle no_bounds and #pragma lendle bounds is
// checked for bounds: when it says both, lendle checks.
#include <stddef.h>
#include "lendle.h"

#pragma lendle no_bounds
#pragma lendle bounds

int third(const int *p) {
  return p[2]; // expect-error: indexing 'p' needs a slice type
}
