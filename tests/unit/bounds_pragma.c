// #pragma lendle no_bounds covers the file it is written in: the
// header's function isn't checked for bounds (bounds_pragma.h), this
// file's are.
#include "bounds_pragma.h"

int sum3(const int *p) {
  return first_two(p) + p[2]; // expect-error: indexing 'p' needs a slice type
}
