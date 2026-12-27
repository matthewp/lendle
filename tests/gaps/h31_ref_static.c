// h31 HOLE (fixed): ref(static) on a parameter or a field is never enforced. A local or a
// heap pointer can be passed for it or stored in it.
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

struct plugin { const char *ref(static) name; };

static void plugin_set_name(struct plugin *p, const char *ref(static) name) { p->name = name; }

// (a) a local buffer passed for a ref(static) parameter
static void load_a(struct plugin *p) {
  char buf[32];
  snprintf(buf, sizeof buf, "plugin-%d", 7);
  plugin_set_name(p, buf); // expect-error: borrows local variable 'buf'
}

// (b) a heap string stored in a ref(static) field, then freed
static void load_b(struct plugin *p) {
  struct sb *own b = sb_new("heap-name");
  p->name = sb_view(b); // expect-error: borrows data owned by 'b'
  sb_free(b);
}

// (c) a caller's borrow of any lifetime passed on as static
static void load_c(struct plugin *p, const char *name) { plugin_set_name(p, name); } // expect-error: this one has lifetime

int main(int argc, char **argv) {
  struct plugin p = {"none"};
  if (argc > 2)
    load_a(&p);
  if (argc > 1)
    load_c(&p, argv[1]);
  else
    load_b(&p);
  puts(p.name); // use after free
  return 0;
}
