// Pointers that libc functions hand back through out-parameters carry
// neither a borrow nor ownership.
#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

// (a) strtol's end pointer points into the buffer
long parse_then_free(void) {
  char *buf = strdup("12 rest");
  if (!buf)
    return 0;
  char *end = NULL;
  long v = strtol(buf, &end, 10);
  free(buf); // expect-error: cannot free 'buf' because it is borrowed
  return v + *end; // use after free
}

// (b) getline allocates into *lineptr: never freed, no leak reported
void first_line(FILE *f) {
  char *own line = NULL;
  size_t cap = 0;
  if (getline(&line, &cap, f) > 0)
    fputs(line, stdout);
} // line leaks // expect-error: 'line' leaks
