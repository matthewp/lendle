// lendle-args: --bounds
// --bounds checks every file, headers included, with no pragma.
#include "bounds_flag.h"

int sum3(const int *p) {
  return last_of(p, 3) + p[2]; // expect-error: indexing 'p' needs a slice type
}
