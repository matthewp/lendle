// r22 (third trial): a trim function's cursors. `char *sp = s, *ep = ...` are
// only read through (memmove reads sp), but lendle inferred every
// unannotated `T *` local mutable from its type, so the three cursors
// into s were "cannot borrow '*s' as mutable more than once". A local
// that is never written through, passed to a mutable parameter, stored
// or returned is a shared borrow now (Rust would write `&*s`).
#include <string.h>
#include "lendle.h"

// (not a bounds test: its indexing and pointer arithmetic go unchecked)
#pragma lendle no_bounds

void trim(char *s, const char *cset) {
  char *end, *sp, *ep;
  size_t len;
  sp = s;
  ep = end = s + strlen(s) - 1;
  while (sp <= end && strchr(cset, *sp)) sp++;
  while (ep > sp && strchr(cset, *ep)) ep--;
  len = (ep - sp) + 1;
  if (s != sp) memmove(s, sp, len);
  s[len] = '\0';
}

size_t span(unsigned char *bk) {
  unsigned char *p = bk;
  while (*p) p++;
  return (size_t)(p - bk);
}

// still rejected: a shared cursor stays live across a write
int stale(char *s) {
  char *r = s;
  s[0] = 'a'; // expect-error: cannot assign to 's[]' because it is borrowed
  return r[1];
}

// still rejected: two writers
void two_writers(char *s) {
  char *a = s;
  char *b = s; // expect-error: cannot borrow '*s' as mutable more than once at a time
  a[0] = 'x';
  b[0] = 'y';
}
