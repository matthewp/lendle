// h33 HOLE (fixed): within one call, only borrows *created by that call* are checked
// against its other arguments. A borrow that already exists (a variable, or the
// result of a nested call) is not: the owner can be moved, or mutated by a call
// in a sibling argument.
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

static void show_and_free(const char *label, struct sb *own b) {
  sb_free(b);
  puts(label);
}
static void show(const char *s, int n) { printf("%s %d\n", s, n); }

int main(int argc, char **argv) {
  (void)argv;
  struct sb *own b = sb_new("hello");
  if (argc == 1) {
    // (a) the view borrows *b; b is moved (and freed) by the same call
    show_and_free(sb_view(b), b); // use after free inside // expect-error: cannot move out of 'b' because it is borrowed
    return 0;
  }
  // (b) the same with the borrow in a variable
  struct sb *own c = sb_new("other");
  const char *v = sb_view(c);
  show_and_free(v, c); // expect-error: cannot move out of 'c' because it is borrowed
  // (c) a sibling argument's call mutates what the first argument borrows
  show(sb_view(b), sb_append(b, " world, and then some more text")); // expect-error: cannot borrow '*b' as mutable
  sb_free(b);
  return 0;
}
