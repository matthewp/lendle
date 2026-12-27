// h35 HOLE (fixed): a goto (or switch) that jumps over `char *own buf = malloc(..)` leaves
// buf with no state at all (not "uninitialized"), so freeing or using it is accepted.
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

static int load(const char *path) {
  int rc = -1;
  FILE *f = fopen(path, "r");
  if (!f)
    goto out; // jumps over buf'"'"'s initialization
  char *own buf = malloc(64);
  if (!buf) {
    fclose(f);
    return -1;
  }
  if (fgets(buf, 64, f))
    rc = 0;
  fclose(f);
out:
  free(buf); // buf is uninitialized on the goto path // expect-error: use of uninitialized owned pointer 'buf'
  return rc;
}

static int pick(int k) {
  switch (k) {
    char *own p;
  case 1:
    p = malloc(4);
    if (!p)
      return 1;
    p[0] = 0;
    [[fallthrough]];
  case 2:
    free(p); // k == 2: p was never assigned // expect-error: use of uninitialized owned pointer 'p'
    break;
  }
  return 0;
}

int main(int argc, char **argv) {
  (void)argv;
  char pad[256];
  memset(pad, 0x41, sizeof pad); // leave non-zero bytes on the stack
  puts(pad[0] ? "x" : "y");
  return argc > 1 ? pick(2) : load("/nonexistent/file");
}
