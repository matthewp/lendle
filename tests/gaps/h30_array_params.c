// h30 HOLE: parameters written with array syntax (T p[], T p[N], T p[static N])
// are not treated as pointers at all: no borrow at the call, no checks in the body.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

// (not a bounds test: its indexing and pointer arithmetic go unchecked)
#pragma lendle no_bounds

struct sb { char *own data; size_t len, cap; };

[[maybe_unused]] static struct sb *own sb_new(const char *s) {
  struct sb *own b = malloc(sizeof *b);
  if (!b) exit(1);
  b->len = strlen(s);
  b->cap = b->len + 1;
  b->data = malloc(b->cap);
  if (!b->data) exit(1);
  memcpy(b->data, s, b->cap);
  return b;
}
[[maybe_unused]] static void sb_free(struct sb *own b) { free(b->data); free(b); }
[[maybe_unused]] static const char *sb_view(const struct sb *b) { return b->data; }
// Appends s; the buffer moves (as realloc may).
[[maybe_unused]] static int sb_append(struct sb *b, const char *s) {
  size_t n = strlen(s);
  char *own bigger = malloc(b->len + n + 1);
  if (!bigger) exit(1);
  memcpy(bigger, b->data, b->len);
  memcpy(bigger + b->len, s, n + 1);
  free(b->data);
  b->data = bigger;
  b->len += n;
  b->cap = b->len + 1;
  return (int)b->len;
}

// (a) frees a field of a struct it only borrows, and doesn't put it back
static void sb_clear(struct sb b[static 1]) { free(b->data); } // expect-error: is moved out of a borrowed struct

// (b) rewrites the buffer; callers don't see a mutable borrow
static void sb_grow(struct sb b[static 1]) { sb_append(b, "............................"); }

// (c) stores a pointer to a local where the caller can see it
static void first_name(const char *names[], int n) {
  char tmp[16] = "temp";
  if (n > 0)
    names[0] = tmp; // expect-error: storing a reference to local variable 'tmp'
}

// (d) one buffer passed as both the mutable and the shared argument
static void copy_into(char dst[], const char src[]) { strcpy(dst, src); }

int main(void) {
  struct sb *own b = sb_new("hello");
  const char *v = sb_view(b);
  sb_grow(b);        // (b) v dangles: the callee's mutable borrow isn't seen // expect-error: cannot borrow '*b' as mutable because it is also borrowed as shared
  puts(v);           // use after free
  sb_clear(b);       // (a)
  sb_free(b);        // double free of b->data
  const char *names[1] = {"x"};
  first_name(names, 1); // (c)
  char buf[8] = "abc";
  copy_into(buf, buf);  // (d) // expect-error: cannot borrow 'buf' as mutable because another argument
  return 0;
}
