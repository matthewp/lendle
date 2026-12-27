// r25 (third trial): the other side of r24, in the callee. bk_insert
// reallocates bk and sets *newp to a place in the new buffer; bk_replace
// takes the cursor in and out (`unsigned char **p`). ref(return) on an
// out-parameter (with *uninit) and ref(bk, return) on an in/out one are
// checked in the body: what the out cursor points to at each return must
// be inside the buffer that is returned.
#include <stdlib.h>
#include "lendle.h"

// (not a bounds test: its indexing and pointer arithmetic go unchecked)
#pragma lendle no_bounds

void use(const unsigned char *p);

unsigned char *own ins(unsigned char *own bk, unsigned char *ref(bk) p,
                       unsigned char *ref(return) *uninit newp) {
  size_t off = (size_t)(p - bk);
  unsigned char *n = realloc(bk, 100);
  if (!n) abort();
  *newp = n + off;
  return n;
}

unsigned char *own rep(unsigned char *own bk, unsigned char *ref(bk, return) *p) {
  size_t off = (size_t)(*p - bk);
  *p = NULL;
  unsigned char *n = realloc(bk, 50);
  if (!n) abort();
  *p = n + off;
  return n;
}

// still rejected: the out cursor points into the old buffer
unsigned char *own old(unsigned char *own bk, unsigned char *ref(return) *uninit newp) {
  *newp = bk + 1;
  unsigned char *n = realloc(bk, 100); // expect-error: cannot move out of 'bk' because it is borrowed
  if (!n) abort();
  return n; // expect-error: '*newp' borrows from 'bk', which this return doesn't return
}

// still rejected: the in/out cursor is left in the old buffer
unsigned char *own left(unsigned char *own bk, unsigned char *ref(bk, return) *p) {
  unsigned char *n = realloc(bk, 50); // expect-error: cannot move out of 'bk' because it is borrowed
  if (!n) abort();
  return n; // expect-error: '*p' borrows from 'bk', which this return doesn't return
}

// still rejected: the cursor parameter after the buffer moved
unsigned char *own late(unsigned char *own bk, unsigned char *ref(bk) p) {
  unsigned char *n = realloc(bk, 100); // expect-error: cannot move out of 'bk' because it is borrowed
  if (!n) abort();
  use(p);
  return n;
}
