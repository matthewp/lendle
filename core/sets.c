// Immutable sorted integer sets: the iset slice type's own functions.
#include <string.h>

#include "core.h"

slice_impl(iset) bool iset_has(const struct iset *s, int32_t x) {
  if (!s)
    return false;
  uint32_t lo = 0, hi = s->n;
  while (lo < hi) {
    uint32_t mid = (lo + hi) / 2;
    if (s->v[mid] < x)
      lo = mid + 1;
    else
      hi = mid;
  }
  return lo < s->n && s->v[lo] == x;
}

slice_impl(iset) bool iset_eq(const struct iset *a, const struct iset *b) {
  uint32_t na = iset_size(a), nb = iset_size(b);
  if (na != nb)
    return false;
  if (na == 0 || a == b)
    return true;
  return memcmp(a->v, b->v, na * sizeof(int32_t)) == 0;
}

lifetimes(r) slice_impl(iset) struct iset *mut(r)
    iset_new(const struct arena *ref(r) A, uint32_t n) {
  struct iset *s = arena_alloc(A, sizeof(struct iset) + n * sizeof(int32_t));
  s->n = n;
  return s;
}

slice_impl(iset) const struct iset *iset_one(const struct arena *A, int32_t x) {
  struct iset *s = iset_new(A, 1);
  s->v[0] = x;
  return s;
}

lifetimes(r) slice_impl(iset) const struct iset *ref(r)
    iset_add(const struct arena *ref(r) A, const struct iset *ref(r) s, int32_t x) {
  if (iset_has(s, x))
    return s;
  uint32_t n = iset_size(s);
  struct iset *t = iset_new(A, n + 1);
  uint32_t i = 0;
  for (; i < n && s->v[i] < x; i++)
    t->v[i] = s->v[i];
  t->v[i] = x;
  for (; i < n; i++)
    t->v[i + 1] = s->v[i];
  return t;
}

// a | b. Returns a or b itself when one contains the other.
lifetimes(r) slice_impl(iset) const struct iset *ref(r) iset_union(const struct arena *ref(r) A,
                                                                  const struct iset *ref(r) a,
                                                                  const struct iset *ref(r) b) {
  uint32_t na = iset_size(a), nb = iset_size(b);
  if (nb == 0 || a == b)
    return a;
  if (na == 0)
    return b;
  // count the union first: if it equals one side, return that side
  uint32_t i = 0, j = 0, n = 0;
  while (i < na && j < nb) {
    if (a->v[i] < b->v[j])
      i++;
    else if (b->v[j] < a->v[i])
      j++;
    else {
      i++;
      j++;
    }
    n++;
  }
  n += (na - i) + (nb - j);
  if (n == na)
    return a;
  if (n == nb)
    return b;
  struct iset *t = iset_new(A, n);
  i = j = n = 0;
  while (i < na && j < nb) {
    if (a->v[i] < b->v[j])
      t->v[n++] = a->v[i++];
    else if (b->v[j] < a->v[i])
      t->v[n++] = b->v[j++];
    else {
      t->v[n++] = a->v[i++];
      j++;
    }
  }
  while (i < na)
    t->v[n++] = a->v[i++];
  while (j < nb)
    t->v[n++] = b->v[j++];
  return t;
}
