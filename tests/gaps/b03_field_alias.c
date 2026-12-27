// b03 FIXED: an alias kept in a struct field or an array element is
// followed like a local one (docs/core.md, "Pointers kept in fields and
// elements"), so the free through it is a free of b->data, and the
// double free is reported where it happens.
//
// (as found:)
// b03 BYPASS (h07): aliases are tracked per local variable only. An alias kept in
// a struct field or an array element is not tracked.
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

struct lifetimes(a) job { struct sb *mut(a) out; };

int main(int argc, char **argv) {
  (void)argv;
  struct sb *own b = sb_new("hello");
  if (argc > 1) {
    struct sb *arr[1];
    arr[0] = b;
    free(arr[0]->data); // (b) through an array element
  } else {
    struct job j = {b};
    free(j.out->data);  // (a) through a struct field
  }
  sb_free(b); // double free of b->data // expect-error: cannot move 'b' while 'b->data' is moved out
  return 0;
}
