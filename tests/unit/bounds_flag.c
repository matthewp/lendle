// lendle-args: --no-bounds
// --no-bounds turns bounds checking off in every file, except one with
// #pragma lendle bounds (bounds_flag.h), which stays checked.
#include "bounds_flag.h"

int sum3(const int *p) {
  return last_of(p, 3) + p[2];
}
