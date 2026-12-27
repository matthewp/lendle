// Slice types with bounds checking on: an owned vector and a borrowed
// view, their own functions (slice_impl), the ways to loop over one, and
// the borrow rules a pointer or a sub-slice taken from the buffer follows
// (it can't outlive a push, which may move the buffer, or a free). Also
// built without lendle: the annotations vanish, the machine code is the
// same as the annotation-free text's.
#include <stdbool.h>
#include <stddef.h>
#include <stdlib.h>
#include "lendle.h"

#pragma lendle bounds

// A growable vector of ints, owning its buffer.
struct vec {
  int *own ptr;
  size_t len;
  size_t cap;
} slice(ptr, len);

// A read-only view of someone else's ints.
struct lifetimes(a) ints {
  const int *ref(a) ptr;
  size_t len;
} slice(ptr, len);

slice_impl(vec) void vec_init(struct vec *uninit v) {
  v->ptr = NULL;
  v->len = 0;
  v->cap = 0;
}

slice_impl(vec) int vec_push(struct vec *v, int x) {
  if (v->len == v->cap) {
    size_t cap = v->cap ? v->cap * 2 : 8;
    int *own p = realloc(v->ptr, cap * sizeof *p);
    if (!p)
      return -1;
    v->ptr = p;
    v->cap = cap;
  }
  v->ptr[v->len++] = x;
  return 0;
}

// The getter: checks its index, as Rust's v[i] does.
slice_impl(vec) int vec_get(const struct vec *v, size_t i) {
  if (i >= v->len)
    abort();
  return v->ptr[i];
}

// A pointer to one element borrows the vector (one pointer parameter:
// the result borrows from it).
slice_impl(vec) int *vec_at(struct vec *v, size_t i) {
  if (i >= v->len)
    abort();
  return &v->ptr[i];
}

// Elements [lo, hi) as a view, which borrows the vector.
lifetimes(a) slice_impl(vec, ints) struct LT(ints, a) vec_slice(const struct vec *ref(a) v,
                                                               size_t lo, size_t hi) {
  if (lo > hi || hi > v->len)
    abort();
  struct LT(ints, a) s = {v->ptr + lo, hi - lo};
  return s;
}

slice_impl(ints) int ints_get(struct ints s, size_t i) {
  if (i >= s.len)
    abort();
  return s.ptr[i];
}

slice_impl(vec) void vec_free(struct vec *clear v) {
  free(v->ptr);
  v->ptr = NULL;
  v->len = v->cap = 0;
}

// Looping: through the getter (inlined, its check goes away when the loop
// condition already proves it), a for-each macro over the getter, an
// iterator holding an index, or a callback.
int sum(const struct vec *v) {
  int t = 0;
  for (size_t i = 0; i < v->len; i++)
    t += vec_get(v, i);
  return t;
}

#define VEC_EACH(v, i, x) for (size_t i = 0; i < (v)->len && ((x) = vec_get((v), i), true); i++)

int sum_each(const struct vec *v) {
  int t = 0, x;
  VEC_EACH(v, i, x)
    t += x;
  return t;
}

struct lifetimes(a) vec_iter {
  const struct vec *ref(a) v;
  size_t i;
};

slice_impl(vec) bool vec_next(struct vec_iter *it, int *out) {
  if (it->i >= it->v->len)
    return false;
  *out = it->v->ptr[it->i++];
  return true;
}

int sum_iter(const struct vec *v) {
  struct vec_iter it = {v, 0};
  int t = 0, x;
  while (vec_next(&it, &x))
    t += x;
  return t;
}

slice_impl(vec) void vec_each(const struct vec *v, void (*fn)(int, void *), void *ctx) {
  for (size_t i = 0; i < v->len; i++)
    fn(v->ptr[i], ctx);
}

static void add(int x, void *ctx) {
  *(int *)ctx += x;
}

int sum_callback(const struct vec *v) {
  int t = 0;
  vec_each(v, add, &t);
  return t;
}

int use_vec(void) {
  struct vec v;
  vec_init(&v);
  for (int k = 0; k < 4; k++)
    if (vec_push(&v, k) != 0) {
      vec_free(&v);
      return -1;
    }
  struct ints mid = vec_slice(&v, 1, 3);
  int t = ints_get(mid, 0) + sum(&v) + sum_each(&v) + sum_iter(&v) + sum_callback(&v);
  *vec_at(&v, 0) = t;
  t += v.ptr[0]; // expect-error: 'v.ptr' is the pointer of slice type 'struct vec'
  vec_free(&v);
  return t;
}

// A pointer into the buffer, kept across a push that may move it.
int pointer_across_push(struct vec *v) {
  int *p = vec_at(v, 0);
  vec_push(v, 1); // expect-error: cannot borrow '*v' as mutable more than once at a time
  return *p;
}

// A view kept across a push, and across a free.
int view_across_push(void) {
  struct vec v;
  vec_init(&v);
  struct ints s = vec_slice(&v, 0, 0);
  vec_push(&v, 1); // expect-error: cannot borrow 'v' as mutable because it is also borrowed as shared
  int r = (int)s.len;
  vec_free(&v);
  return r;
}

int view_after_free(void) {
  struct vec v;
  vec_init(&v);
  struct ints s = vec_slice(&v, 0, 0);
  vec_free(&v); // expect-error: cannot borrow 'v' as mutable because it is also borrowed as shared
  return (int)s.len;
}

// Inside the type's own functions, a pointer into the buffer can't be
// kept across realloc either.
slice_impl(vec) int vec_grow_badly(struct vec *v) {
  int *first = v->ptr;
  int *own p = realloc(v->ptr, 2 * v->cap * sizeof *p); // expect-error: cannot move out of 'v->ptr' because it is borrowed
  if (!p)
    return -1;
  v->ptr = p;
  v->cap *= 2;
  return *first;
}
