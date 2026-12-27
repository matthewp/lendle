// Bounds checking is opt-in: without --bounds or #pragma lendle bounds,
// indexing, pointer arithmetic and a slice type's fields are as they
// always were (bounds.c has the same code with it on).
#include <stddef.h>
#include <stdlib.h>
#include "lendle.h"

struct ints {
  int *own ptr;
  size_t len;
} slice(ptr, len);

slice_impl(ints) int ints_get(const struct ints *s, size_t i) {
  if (i >= s->len)
    abort();
  return s->ptr[i];
}

int plain(int *p, const int *q, size_t i, struct ints *s) {
  int a[8] = {0};
  int t = p[i] + *(p + 1) + (int)(p - q) + a[i] + *(a + 7);
  p++;
  p += 2;
  t += s->ptr[i] + *s->ptr + ints_get(s, i);
  s->len--;
  return t;
}
