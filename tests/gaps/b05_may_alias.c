// b05 BYPASS (h07): a store through an alias that may point to x or to y marks
// *both* as holding a value again (a strong update on a may-alias set).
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

static void f(struct sb *own x, struct sb *own y, int c) {
  struct sb *a = x;
  free(a->data);           // x->data is freed
  if (c) {
    a = y;
    free(a->data);         // y->data is freed
  }
  a->data = strdup("new"); // repairs whichever a points to
  a->len = 3;
  // (y->data is repaired on every path: when it was freed, through a, a still
  // points to y. x->data's free went through a, but a was then re-pointed,
  // so the repair can't be credited to x. Rust rejects the first free
  // through a already.)
  sb_free(x);              // c != 0: x->data was never replaced -> double free // expect-error: cannot move 'x' while 'x->data' is moved out
  sb_free(y);
}

int main(void) {
  f(sb_new("x"), sb_new("y"), 1);
  return 0;
}
