// #pragma lendle no_bounds turns bounds checking off for the file it is
// in: indexing, pointer arithmetic and a slice type's fields are as they
// were before bounds were checked (bounds.c has the same code checked).
#include <stddef.h>
#include <stdlib.h>
#include "lendle.h"

#pragma lendle no_bounds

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
  for (int k = 0; k <= 8; k++)
    t += a[k];
  return t;
}
