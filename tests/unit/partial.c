// A struct whose owned field was freed or moved out can't be lent whole
// until the field is given a value again (Rust: "borrow of partially moved
// value"). An owner can't be advanced in place, since free() needs the
// pointer the allocation returned; advance a borrow of it instead.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

// (not a bounds test: its indexing and pointer arithmetic go unchecked)
#pragma lendle no_bounds

struct buf {
  char *own data;
  size_t len;
};

size_t buf_len(const struct buf *b) { return b->len; }
void buf_clear(struct buf *b) { b->len = 0; }

void lend_after_free(void) {
  struct buf b = {strdup("x"), 1};
  free(b.data);
  buf_clear(&b); // expect-error: cannot borrow 'b' while 'b.data' is moved out or freed
  b.data = NULL;
}

void lend_after_move(void) {
  struct buf b = {strdup("x"), 1};
  char *own taken = b.data;
  printf("%zu\n", buf_len(&b)); // expect-error: cannot borrow 'b' while 'b.data' is moved out or freed
  free(taken);
  b.data = NULL;
}

// giving the field a value again makes the struct whole
void refilled(void) {
  struct buf b = {strdup("x"), 1};
  free(b.data);
  b.data = strdup("y");
  buf_clear(&b);
  free(b.data);
}

// the fields that are still valid can be used on their own
void other_fields(void) {
  struct buf b = {strdup("x"), 1};
  free(b.data);
  b.len = 0;
  b.data = NULL;
}

void through_pointer(struct buf *b) {
  free(b->data);
  buf_clear(b); // expect-error: cannot borrow '*b' while 'b->data' is moved out or freed
  b->data = strdup("z");
}

// advancing the owner
void advanced(void) {
  char *p = strdup("  x");
  if (!p)
    return;
  while (*p == ' ')
    p++; // expect-error: cannot advance owned pointer 'p'
  free(p);
}

void stepped(char *own p) {
  p += 2; // expect-error: cannot advance owned pointer 'p'
  free(p);
}

// advancing a borrow of it is fine
void cursor(void) {
  char *p = strdup("  x");
  if (!p)
    return;
  char *q = p;
  while (*q == ' ')
    q++;
  puts(q);
  free(p);
}
