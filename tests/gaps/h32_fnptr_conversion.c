// h32 HOLE (fixed): a function is converted to a function pointer type whose annotations
// differ (own vs. borrowed) with no diagnostic; calls then follow the pointer type.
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

static void sb_touch(struct sb *b) { b->data[0] = 'X'; }
static void each(struct sb *b, void (*fn)(struct sb *)) { fn(b); }
struct ops { void (*close)(struct sb *); };

int main(int argc, char **argv) {
  (void)argv;
  struct sb *own b = sb_new("hello");
  // (a) sb_free takes `struct sb *own`; the pointer type says it borrows
  void (*fn)(struct sb *) = sb_free; // expect-error: doesn't match the function pointer type
  if (argc == 1) {
    fn(b);
    sb_touch(b); // use after free
    sb_free(b);  // double free
    return 0;
  }
  // (b) the same through a callback parameter and a vtable field
  struct ops ops = {sb_free}; // expect-error: doesn't match the function pointer type
  each(b, sb_free); // expect-error: doesn't match the function pointer type
  ops.close(b);
  // (c) libc's free behind a local function pointer
  char *own p = malloc(8);
  void (*release)(void *) = free; // expect-error: doesn't match the function pointer type
  release(p);
  release(p);
  free(p);
  sb_free(b);
  return 0;
}
