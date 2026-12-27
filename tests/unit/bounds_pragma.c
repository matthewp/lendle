// #pragma lendle bounds covers the file it is written in: the header's
// function is checked (bounds_pragma.h), this file's aren't.
#include "bounds_pragma.h"

int sum3(const int *p) {
  return first_two(p) + p[2];
}
