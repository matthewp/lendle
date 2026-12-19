// Jumping backward over a declaration ends that variable's lifetime and
// starts a new one, but borrows of the old one are not checked. (The same
// code written as a for loop is rejected: "'x' does not live long enough".)
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

int sum_prev(int n) {
  const int *prev = NULL;
  int sum = 0;
again:;
  int x = n; // known-gap: 'x' does not live long enough
  if (prev)
    sum += *prev; // points at the previous x
  prev = &x;
  if (n-- > 0)
    goto again;
  return sum;
}
