// Heartbleed's shape (a length read from the wire, trusted) with bounds
// checking on: the pointer version is flagged where it indexes and
// offsets; with slice types, a length past the record aborts in
// bytes_sub, and the check that belongs there returns instead. Also built
// without lendle (same machine code as the annotation-free text).
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

#pragma lendle bounds

size_t echo(unsigned char *out, const unsigned char *rec, size_t reclen) {
  (void)reclen;
  size_t n = ((size_t)rec[0] << 8) | rec[1]; // expect-error: indexing 'rec' needs a slice type
  memcpy(out, rec + 2, n); // expect-error: pointer arithmetic on 'rec' needs a slice type
  return n;
}

struct lifetimes(a) bytes {
  const unsigned char *ref(a) ptr;
  size_t len;
} slice(ptr, len);

struct lifetimes(a) bytes_mut {
  unsigned char *mut(a) ptr;
  size_t len;
} slice(ptr, len);

slice_impl(bytes) unsigned char bytes_at(struct bytes b, size_t i) {
  if (i >= b.len)
    abort();
  return b.ptr[i];
}

// Bytes [lo, hi) of b.
lifetimes(a) slice_impl(bytes) struct LT(bytes, a) bytes_sub(struct LT(bytes, a) b, size_t lo,
                                                            size_t hi) {
  if (lo > hi || hi > b.len)
    abort();
  struct LT(bytes, a) s = {b.ptr + lo, hi - lo};
  return s;
}

// All of src, to the start of dst.
slice_impl(bytes, bytes_mut) void bytes_copy(struct bytes_mut dst, struct bytes src) {
  if (src.len > dst.len)
    abort();
  memcpy(dst.ptr, src.ptr, src.len);
}

// The record claims n bytes: if it hasn't got them, bytes_sub aborts.
size_t echo_slices(struct bytes_mut out, struct bytes rec) {
  size_t n = ((size_t)bytes_at(rec, 0) << 8) | bytes_at(rec, 1);
  bytes_copy(out, bytes_sub(rec, 2, 2 + n));
  return n;
}

// The same, with the check the fix added: a short record is ignored.
size_t echo_fixed(struct bytes_mut out, struct bytes rec) {
  if (rec.len < 2)
    return 0;
  size_t n = ((size_t)bytes_at(rec, 0) << 8) | bytes_at(rec, 1);
  if (n > rec.len - 2 || n > out.len)
    return 0;
  bytes_copy(out, bytes_sub(rec, 2, 2 + n));
  return n;
}
