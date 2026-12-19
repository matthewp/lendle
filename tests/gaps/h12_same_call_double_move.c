// One owner passed for two parameters of the same call.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

void sink2(char *own a, char *own b) {
  free(a);
  free(b);
}
void sink_and_read(char *own a, const char *b) {
  free(a);
  (void)b;
}
size_t consume_len(char *own a, size_t n) {
  free(a);
  return n;
}

// (a) moved twice
void twice(void) {
  char *p = strdup("x");
  sink2(p, p); // double free // expect-error: use of moved value 'p'
}

// (b) moved and lent
void move_and_lend(void) {
  char *p = strdup("x");
  sink_and_read(p, p); // expect-error: use of moved value 'p'
}
