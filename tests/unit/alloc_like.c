// Allocator wrappers (Rust's GlobalAlloc: alloc, alloc_zeroed, realloc,
// dealloc): alloc_like / zalloc_like / realloc_like / dealloc_like give a
// function malloc's, calloc's, realloc's or free's semantics, whatever its
// other arguments (a debug allocator's __FILE__ and __LINE__ create no
// borrows). The pointer taken is the first own parameter, else the first
// pointer parameter. realloc_like, like realloc, takes the pointer only
// when it returns non-NULL; on NULL the caller still owns it.
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

// (not a bounds test: its indexing and pointer arithmetic go unchecked)
#pragma lendle no_bounds

alloc_like void *own dbg_malloc(size_t n, int line, const char *file);
zalloc_like void *own dbg_calloc(size_t m, size_t n, int line, const char *file);
realloc_like void *own dbg_realloc(void *p, size_t n, int line, const char *file);
dealloc_like void dbg_free(void *p, int line, const char *file);
#define MALLOC(n) dbg_malloc(n, __LINE__, __FILE__)
#define CALLOC(m, n) dbg_calloc(m, n, __LINE__, __FILE__)
#define REALLOC(p, n) dbg_realloc(p, n, __LINE__, __FILE__)
#define FREE(p) dbg_free(p, __LINE__, __FILE__)

struct buf {
  char *own data;
  size_t len;
};

char *own two(size_t n) {
  char *own a = MALLOC(n);
  char *own b = MALLOC(n); // no borrow of __FILE__ held by a
  if (!a || !b) {
    FREE(a);
    FREE(b);
    return NULL;
  }
  FREE(b);
  return a;
}
void drop_buf(struct buf *drop b) {
  FREE(b->data); // freeing a drop parameter's field
}
void zeroed(void) {
  struct buf *own b = CALLOC(1, sizeof *b);
  if (!b)
    return;
  FREE(b->data); // NULL fields
  FREE(b);
}
int grow(struct buf *b, size_t n) {
  char *own nd = REALLOC(b->data, n);
  if (!nd)
    return -1; // b->data is still the caller's
  b->data = nd;
  return 0;
}
int grow_libc(struct buf *b, size_t n) {
  char *own nd = realloc(b->data, n);
  if (!nd)
    return -1;
  b->data = nd;
  return 0;
}
int grow_leak(struct buf *b, size_t n) {
  b->data = REALLOC(b->data, n); // expect-error: assigning to 'b->data' leaks the owned pointer it held
  return b->data ? 0 : -1;
}
void grow_libc_leak(char *own p) {
  p = realloc(p, 8); // expect-error: assigning to 'p' leaks the owned pointer it held
  free(p);
}
void use_after_realloc(char *own p) {
  char *own q = realloc(p, 8);
  if (!q) {
    free(p);
    return;
  }
  p[0] = 0; // expect-error: use of moved value 'p'
  free(q);
}
void double_free(void) {
  char *own p = MALLOC(4);
  FREE(p);
  FREE(p); // expect-error: double free of 'p'
}
void leak(void) {
  char *own p = MALLOC(4);
  (void)p;
} // expect-error: 'p' leaks
void overlap(char *p, size_t n) {
  memmove(p, p + 1, n); // memmove may overlap
}
void reset(struct buf *b) {
  free(b->data);
  memset(b, 0, sizeof *b); // zeroing after a free leaves NULL
}
dealloc_like void free_nothing(int x); // expect-error: 'free_nothing' is dealloc_like but has no pointer parameter
