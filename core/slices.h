// Slice types for the checker core. The core checks itself with bounds
// checking on (README, "Self-check"), so every array it indexes is a slice
// type, and only the type's own functions (slice_impl) index it. Each of
// them checks the index and stops the program if it is out of range: that
// would be a bug in lendle, never in the code being checked.
//
// The IR's tables (lendle_ir.h) are read-only and outlive the run. Their
// getters take the slice by value: ir_node(fn->nodes, i) is a pointer to
// node i; ir_str, ir_id, ir_byte and ir_i64 give the value itself.
//
// The core's own arrays live in its arena. SLICE(name, T) declares
//   struct name { T *v; uint32_t n; }         n elements at v
// and its functions:
//   name_get(s, i)      element i (a copy)
//   name_ref(s, i)      a pointer to it, to read
//   name_at(s, i)       a pointer to it, to write through
//   name_new(A, n)      n elements in arena A, not initialized
//   name_znew(A, n)     ...all bits zero
//   name_fill(s, byte)  every byte of every element set to byte (memset)
// SLICE_PTR(name, T) is the same for elements that are pointers, without
// name_ref. VEC(name, T) is a growable one, struct name { T *v; uint32_t
// n, cap; }, which adds
//   name_reserve(A, s, need)  room for need elements (doubling)
//   name_push(A, s, x)        x at the end
//   name_resize(A, s, k)      k elements (new ones not initialized)
//   name_truncate(s, k)       the first k only (k <= n)
//   name_clear(s)             none
//   name_pop(s)               the last element, removed (n > 0)
//   name_insert(A, s, i, x)   x at i, the rest moved up (i <= n)
//   name_erase(s, i)          element i removed, the rest moved down
//   name_copy(A, d, src)      d holds what src holds (its own buffer)
#pragma once

#include <stdint.h>
#include <string.h>

#include "arena.h"
#include "lendle.h"
#include "lendle_ir.h"

// An index out of range: prints a message and aborts (check.c).
__attribute__((noreturn, cold)) void slice_oob(void);

// ---------------------------------------------------------------------------
// The IR's tables

#define IR_GETTER(fn, sl, T)                                                                   \
  slice_impl(sl) static inline const T *ref(static) fn(struct sl s, uint32_t i) {               \
    if (i >= s.n)                                                                              \
      slice_oob();                                                                             \
    return &s.v[i];                                                                            \
  }
#define IR_VALUE(fn, sl, T)                                                                    \
  slice_impl(sl) static inline T fn(struct sl s, uint32_t i) {                                  \
    if (i >= s.n)                                                                              \
      slice_oob();                                                                             \
    return s.v[i];                                                                             \
  }

IR_VALUE(ir_id, lendle_list, lendle_id)
IR_VALUE(ir_byte, lendle_bytes, uint8_t)
IR_VALUE(ir_i64, lendle_i64s, int64_t)
slice_impl(lendle_strs) static inline const char *ref(static) ir_str(struct lendle_strs s,
                                                                      uint32_t i) {
  if (i >= s.n)
    slice_oob();
  return s.v[i];
}
// A table of names (static const char *const names[] = {...}) as a
// lendle_strs, to index with ir_str: strs_of(names, sizeof names / sizeof
// names[0]).
slice_impl(lendle_strs) static inline struct lendle_strs strs_of(
    const char *ref(static) const *ref(static) v, uint32_t n) {
  struct lendle_strs s = {0};
  s.v = v;
  s.n = n;
  return s;
}
IR_GETTER(ir_type, lendle_types, struct lendle_type)
IR_GETTER(ir_record, lendle_records, struct lendle_record)
IR_GETTER(ir_field, lendle_fields, struct lendle_field)
IR_GETTER(ir_sig, lendle_sigs, struct lendle_sig)
IR_GETTER(ir_decl, lendle_decls, struct lendle_decl)
IR_GETTER(ir_fn, lendle_fns, struct lendle_fn)
IR_GETTER(ir_param, lendle_params, struct lendle_param)
IR_GETTER(ir_var, lendle_vars, struct lendle_var)
IR_GETTER(ir_node, lendle_nodes, struct lendle_node)
IR_GETTER(ir_block, lendle_blocks, struct lendle_block)
IR_GETTER(ir_elem, lendle_elems, struct lendle_elem)
IR_GETTER(ir_list, lendle_lists, struct lendle_list)

// A C string's characters, without the NUL.
struct lifetimes(r) chars {
  const char *ref(r) v;
  uint32_t n;
} slice(v, n);

lifetimes(r) slice_impl(chars) static inline struct LT(chars, r) chars_of(const char *ref(r) s) {
  struct LT(chars, r) c = {0};
  c.v = s;
  c.n = (uint32_t)strlen(s);
  return c;
}
lifetimes(r) slice_impl(chars) static inline char chars_get(const struct LT(chars, r) *c,
                                                           uint32_t i) {
  if (i >= c->n)
    slice_oob();
  return c->v[i];
}

// ---------------------------------------------------------------------------
// The core's own

#define SLICE_TYPE_(name, T, ...)                                                              \
  struct lifetimes(r) name {                                                                   \
    T *mut(r) v;                                                                               \
    uint32_t n __VA_ARGS__;                                                                    \
  } slice(v, n);                                                                               \
  lifetimes(r) slice_impl(name) static inline T name##_get(const struct LT(name, r) *s,        \
                                                           uint32_t i) {                       \
    if (i >= s->n)                                                                             \
      slice_oob();                                                                             \
    return s->v[i];                                                                            \
  }                                                                                            \
  lifetimes(a, r) slice_impl(name) static inline T *mut(a)                                     \
      name##_at(struct LT(name, r) *mut(a) s, uint32_t i) {                                    \
    if (i >= s->n)                                                                             \
      slice_oob();                                                                             \
    return &s->v[i];                                                                           \
  }

#define SLICE_REF_(name, T)                                                                    \
  lifetimes(a, r) slice_impl(name) static inline const T *ref(a)                               \
      name##_ref(const struct LT(name, r) *ref(a) s, uint32_t i) {                             \
    if (i >= s->n)                                                                             \
      slice_oob();                                                                             \
    return &s->v[i];                                                                           \
  }

#define SLICE_NEW_(name, T)                                                                    \
  lifetimes(r) slice_impl(name) static inline struct LT(name, r)                               \
      name##_new(const struct arena *ref(r) A, uint32_t n) {                                   \
    struct LT(name, r) s = {0};                                                                \
    s.v = arena_alloc(A, (size_t)n * sizeof(T));                                               \
    s.n = n;                                                                                   \
    return s;                                                                                  \
  }                                                                                            \
  lifetimes(r) slice_impl(name) static inline struct LT(name, r)                               \
      name##_znew(const struct arena *ref(r) A, uint32_t n) {                                  \
    struct LT(name, r) s = {0};                                                                \
    s.v = arena_zalloc(A, (size_t)n * sizeof(T));                                              \
    s.n = n;                                                                                   \
    return s;                                                                                  \
  }                                                                                            \
  lifetimes(r) slice_impl(name) static inline void name##_fill(struct LT(name, r) *s, int byte) { \
    if (s->n)                                                                                  \
      memset(s->v, byte, (size_t)s->n * sizeof(T));                                            \
  }

#define VEC_OPS_(name, T)                                                                      \
  lifetimes(r) slice_impl(name) static inline void name##_reserve(const struct arena *ref(r) A, \
                                                                 struct LT(name, r) *s,        \
                                                                 uint32_t need) {              \
    if (need <= s->cap)                                                                        \
      return;                                                                                  \
    uint32_t cap = s->cap ? s->cap * 2 : 8;                                                    \
    while (cap < need)                                                                         \
      cap *= 2;                                                                                \
    T *mut(r) nv = arena_alloc(A, (size_t)cap * sizeof(T));                                    \
    if (s->n)                                                                                  \
      memcpy(nv, s->v, (size_t)s->n * sizeof(T));                                              \
    s->v = nv;                                                                                 \
    s->cap = cap;                                                                              \
  }                                                                                            \
  lifetimes(r) slice_impl(name) static inline void name##_push(const struct arena *ref(r) A,   \
                                                              struct LT(name, r) *s, T x) {    \
    name##_reserve(A, s, s->n + 1);                                                            \
    s->v[s->n++] = x;                                                                          \
  }                                                                                            \
  lifetimes(r) slice_impl(name) static inline void name##_resize(const struct arena *ref(r) A, \
                                                                struct LT(name, r) *s,         \
                                                                uint32_t k) {                  \
    name##_reserve(A, s, k);                                                                   \
    s->n = k;                                                                                  \
  }                                                                                            \
  lifetimes(r) slice_impl(name) static inline void name##_truncate(struct LT(name, r) *s,      \
                                                                  uint32_t k) {                \
    if (k > s->n)                                                                              \
      slice_oob();                                                                             \
    s->n = k;                                                                                  \
  }                                                                                            \
  lifetimes(r) slice_impl(name) static inline void name##_clear(struct LT(name, r) *s) {        \
    s->n = 0;                                                                                  \
  }                                                                                            \
  lifetimes(r) slice_impl(name) static inline T name##_pop(struct LT(name, r) *s) {             \
    if (!s->n)                                                                                 \
      slice_oob();                                                                             \
    return s->v[--s->n];                                                                       \
  }                                                                                            \
  lifetimes(r) slice_impl(name) static inline void name##_insert(const struct arena *ref(r) A, \
                                                                struct LT(name, r) *s,         \
                                                                uint32_t i, T x) {             \
    if (i > s->n)                                                                              \
      slice_oob();                                                                             \
    name##_reserve(A, s, s->n + 1);                                                            \
    for (uint32_t k = s->n; k > i; k--)                                                        \
      s->v[k] = s->v[k - 1];                                                                   \
    s->v[i] = x;                                                                               \
    s->n++;                                                                                    \
  }                                                                                            \
  lifetimes(r) slice_impl(name) static inline void name##_erase(struct LT(name, r) *s,         \
                                                               uint32_t i) {                   \
    if (i >= s->n)                                                                             \
      slice_oob();                                                                             \
    for (uint32_t k = i; k + 1 < s->n; k++)                                                    \
      s->v[k] = s->v[k + 1];                                                                   \
    s->n--;                                                                                    \
  }                                                                                            \
  lifetimes(r) slice_impl(name) static inline void name##_copy(const struct arena *ref(r) A,   \
                                                              struct LT(name, r) *d,           \
                                                              const struct LT(name, r) *src) { \
    d->n = 0;                                                                                  \
    name##_reserve(A, d, src->n);                                                              \
    if (src->n)                                                                                \
      memcpy(d->v, src->v, (size_t)src->n * sizeof(T));                                        \
    d->n = src->n;                                                                             \
  }

#define SLICE(name, T)                                                                         \
  SLICE_TYPE_(name, T)                                                                         \
  SLICE_REF_(name, T)                                                                          \
  SLICE_NEW_(name, T)
#define SLICE_PTR(name, T)                                                                     \
  SLICE_TYPE_(name, T)                                                                         \
  SLICE_NEW_(name, T)
#define VEC(name, T)                                                                           \
  SLICE_TYPE_(name, T, , cap)                                                                  \
  SLICE_REF_(name, T)                                                                          \
  VEC_OPS_(name, T)

SLICE(u8s, uint8_t)
SLICE(bools, bool)
SLICE(u16s, uint16_t)
SLICE(i32s, int32_t)
SLICE(u32s, uint32_t)
SLICE(i64s, int64_t)
SLICE(u64s, uint64_t)
