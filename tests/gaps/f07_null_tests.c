// f07 FALSE POSITIVE: null tests lendle doesn't recognise, so the early return on
// the null branch is reported as a leak.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

#define unlikely(x) __builtin_expect(!!(x), 0)

// (a) the kernel-style unlikely()
static int a(void) {
  char *p = malloc(8);
  if (unlikely(!p))
    return -1; // reported: 'p' leaks // known-fp: 'p' leaks
  p[0] = 0;
  free(p);
  return 0;
}
// (b) the test is made on a borrow of the owner
static int b(void) {
  char *own p = malloc(8);
  char *cur = p;
  if (!cur)
    return -1; // reported: 'p' leaks // known-fp: 'p' leaks
  cur[0] = 0;
  free(p);
  return 0;
}

int main(void) { return a() + b(); }
