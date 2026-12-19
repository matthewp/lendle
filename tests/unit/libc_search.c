// strchr and friends take const char * and return char * into it: the
// result is a shared borrow when the argument is one.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

void clobber(const char *s) {
  char *x = strchr(s, 'x');
  if (x)
    *x = 'y'; // expect-error: cannot assign through shared reference '*x'
}

void clobber_direct(const char *s, size_t n) {
  *(char *)memchr(s, 'x', n) = 'y'; // expect-error: cannot assign through shared reference '*memchr(...)'
}

// a mutable buffer: fine
void chomp(char *line) {
  char *nl = strchr(line, '\n');
  if (nl)
    *nl = 0;
}

// reading through it: fine
size_t prefix(const char *s) {
  const char *sp = strchr(s, ' ');
  return sp ? (size_t)(sp - s) : strlen(s);
}

// getenv's result isn't a borrow of its argument
void home(void) {
  char *h = getenv("HOME");
  if (h)
    puts(h);
}
