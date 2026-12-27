// A struct whose owned field has been freed or moved can still be borrowed
// whole; a mut borrow even resets the field to "valid".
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
size_t sb_len(const struct sb *b) { return strlen(b->data); }
void sb_append(struct sb *b, const char *s) {
  size_t n = strlen(s);
  char *bigger = realloc(b->data, b->len + n + 1);
  if (!bigger)
    exit(1);
  memcpy(bigger + b->len, s, n + 1);
  b->data = bigger;
  b->len += n;
}

// (a) field freed, then the struct is lent mutably: the callee reallocs a
// freed pointer, and afterwards b->data counts as valid again
void mut_after_field_free(void) {
  struct sb *b = sb_new("x");
  free(b->data);
  sb_append(b, "y"); // callee uses freed b->data // expect-error: cannot borrow '*b' while 'b->data' is moved out or freed
  // the rejected borrow doesn't repair b->data, as in Rust
  sb_free(b); // expect-error: cannot move 'b' while 'b->data' is moved out or uninitialized
}

// (b) field freed, then the struct is lent shared
void ref_after_field_free(void) {
  struct sb *b = sb_new("x");
  free(b->data);
  printf("%zu\n", sb_len(b)); // callee reads freed b->data // expect-error: cannot borrow '*b' while 'b->data' is moved out or freed
  b->data = NULL;
  sb_free(b);
}

// (c) the same with a local struct value
void local_struct(void) {
  struct sb s = {strdup("x"), 1};
  free(s.data);
  sb_append(&s, "y"); // expect-error: cannot borrow 's' while 's.data' is moved out or freed
  free(s.data); // expect-error: double free of 's.data'
}
