// A field or element reached through a call result (f(x)->field,
// &f(x)->field, f(x)[i]) loses the borrow of the argument.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

// (not a bounds test: its indexing and pointer arithmetic go unchecked)
#pragma lendle no_bounds

struct sb {
  char *own data;
  size_t len;
};

struct sb *own sb_new(const char *s) {
  struct sb *b = malloc(sizeof *b);
  if (!b)
    exit(1);
  b->data = strdup(s);
  b->len = strlen(s);
  return b;
}
void sb_free(struct sb *own b) {
  free(b->data);
  free(b);
}

struct sb *self(struct sb *b) { return b; }
const struct sb *cself(const struct sb *b) { return b; }

// (a) pointer to a field of the result
void addr_of_field(void) {
  struct sb *b = sb_new("x");
  size_t *n = &self(b)->len;
  sb_free(b); // expect-error: cannot move out of 'b' because it is borrowed
  *n = 3; // write after free
}

// (b) a pointer field read out of the result
void field_value(void) {
  struct sb *b = sb_new("x");
  const char *d = cself(b)->data;
  sb_free(b); // expect-error: cannot move out of 'b' because it is borrowed
  puts(d); // use after free
}

// (c) an element of the result
char *skip(char *s) { return s + 1; }
void elem_addr(void) {
  char *buf = strdup("hello");
  if (!buf)
    return;
  char *c = &skip(buf)[1];
  free(buf); // expect-error: cannot free 'buf' because it is borrowed
  *c = 'x'; // write after free
}
