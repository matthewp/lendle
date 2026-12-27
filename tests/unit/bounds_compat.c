// lendle-args: --bounds
// --bounds, which turned bounds checking on before it was the default,
// is still accepted and changes nothing.
#include <stddef.h>

int third(const int *p) {
  return p[2]; // expect-error: indexing 'p' needs a slice type
}
