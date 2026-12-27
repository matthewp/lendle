// A slice type's pointer may be an array field: a fixed-size buffer or a
// flexible array member. Only the type's own functions index it or set
// its length, as with a pointer field.
#include <stddef.h>
#include <stdlib.h>
#include "lendle.h"

struct line {
  char buf[8];
  size_t len;
} slice(buf, len);

slice_impl(line) static char line_get(const struct line *l, size_t i) {
  if (i >= l->len)
    abort();
  return l->buf[i];
}

slice_impl(line) static void line_push(struct line *l, char c) {
  if (l->len >= sizeof l->buf)
    abort();
  l->buf[l->len++] = c;
}

char line_last(struct line *l) {
  line_push(l, '.');
  return line_get(l, l->len - 1);
}

char peek(const struct line *l) {
  return l->buf[0]; // expect-error: 'l->buf' is the pointer of slice type 'struct line'
}

void cut(struct line *l) {
  l->len = 0; // expect-error: 'l->len' is the length of slice type 'struct line'
}

// n ints allocated with the struct
struct ints {
  size_t n;
  int v[];
} slice(v, n);

slice_impl(ints) static struct ints *own ints_new(size_t n) {
  struct ints *own s = malloc(sizeof(struct ints) + n * sizeof(int));
  if (!s)
    abort();
  s->n = n;
  for (size_t i = 0; i < n; i++)
    s->v[i] = 0;
  return s;
}

slice_impl(ints) static int ints_get(const struct ints *s, size_t i) {
  if (i >= s->n)
    abort();
  return s->v[i];
}

int ints_sum(size_t n) {
  struct ints *own s = ints_new(n);
  int sum = 0;
  for (size_t i = 0; i < s->n; i++)
    sum += ints_get(s, i);
  sum += s->v[1]; // expect-error: 's->v' is the pointer of slice type 'struct ints'
  free(s);
  return sum;
}
