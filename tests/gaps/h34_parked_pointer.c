// h34 HOLE (fixed): a pointer read back out of an unannotated slot (array element, *pp)
// is used to mutate with no check, while a shared borrow of the same data is alive.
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

int main(int argc, char **argv) {
  (void)argv;
  struct sb *own b = sb_new("hello");
  struct sb *slots[1];
  const char *v = sb_view(b);
  slots[0] = b;                 // recorded as a shared borrow of *b
  sb_append(slots[0], " world, and then some more text"); // mutated through it // expect-error: cannot borrow '*b' as mutable because it is also borrowed as shared
  puts(v);                      // use after free
  if (argc > 1) {
    char buf[8] = "abc";
    char *t[1];
    const char *w = buf;
    t[0] = buf;
    t[0][0] = 'x';              // (b) write through the slot while w is alive // expect-error: cannot assign to 'buf' because it is borrowed
    puts(w);
  }
  sb_free(b);
  return 0;
}
