// b02 BYPASS (h07): an alias that comes back from a call (a getter, a lookup) is
// not an alias to the checker, so a field freed through it stays valid in the original.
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

static struct sb *pick(struct sb *b) { return b; }

// (b) through a parameter: moved out of a borrowed struct, never put back
static void wipe(struct sb *p) {
  struct sb *a = pick(p);
  free(a->data);
} // expect-error: 'a->data' is moved out of a borrowed struct and not replaced before 'a' changes

int main(int argc, char **argv) {
  (void)argv;
  struct sb *own b = sb_new("hello");
  if (argc > 1)
    wipe(b);
  else {
    struct sb *a = pick(b);
    free(a->data);
  } // expect-error: 'a->data' is moved out of a borrowed struct and not replaced before 'a' changes
  sb_free(b); // double free of b->data
  return 0;
}
