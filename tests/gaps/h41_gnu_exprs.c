// h41 HOLE (fixed): GNU statement expressions and the two-operand `a ?: b` have no value
// to the checker, so moves and borrows through them are lost.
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

#define LOGGED(p) ({ fprintf(stderr, "release %p\n", (void *)(p)); (p); })

static const char *name_or(const char *dflt) {
  char tmp[16] = "local";
  const char *r = (tmp[0] ? tmp : NULL) ?: dflt; // may be tmp
  return r;                                      // returns a pointer to a local // expect-error: returning a reference to local variable 'tmp'
}

int main(int argc, char **argv) {
  (void)argv;
  if (argc > 1)
    puts(name_or("b"));
  char *own p = strdup("x");
  free(LOGGED(p)); // p is freed through the statement expression
  free(p);         // double free // expect-error: double free of 'p'
  return 0;
}
