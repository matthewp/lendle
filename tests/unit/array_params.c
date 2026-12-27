// A parameter written as an array (T p[], T p[N], T p[static N]) is the
// pointer it decays to, with the same defaults and checks.
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

// (not a bounds test: its indexing and pointer arithmetic go unchecked)
#pragma lendle no_bounds

struct sb {
  char *own data;
};

void zap(struct sb b[static 1]) { free(b->data); } // expect-error: 'b->data' is moved out of a borrowed struct

void reset(struct sb b[1]) {
  free(b->data);
  b->data = NULL;
}

void keep_local(const char *names[], int n) {
  char tmp[4] = "abc";
  if (n)
    names[0] = tmp; // expect-error: storing a reference to local variable 'tmp'
}

void fill(char dst[], const char src[]) { strcpy(dst, src); }

void same_buffer(void) {
  char buf[8] = "abc";
  fill(buf, buf); // expect-error: cannot borrow 'buf' as mutable because another argument
}

// the result borrows the array parameter, as it would a pointer one
const char *first(const char s[]) { return s; }

int sum(const int v[], int n) {
  int t = 0;
  for (int i = 0; i < n; i++)
    t += v[i];
  return t;
}

void write_through_const(const int v[]) {
  int *w = (int *)v;
  w[0] = 1; // expect-error: cannot assign through shared reference '*w'
}
