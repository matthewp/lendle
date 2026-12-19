// FALSE POSITIVE: the usual getline loop. The buffer is allocated through
// the out-parameter, so 'line' is inferred as a borrow and free() is
// rejected. (With 'char *own line' it passes, and then forgetting the
// free is not reported: see h19.)
#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

void cat(FILE *f) {
  char *line = NULL;
  size_t cap = 0;
  while (getline(&line, &cap, f) > 0)
    fputs(line, stdout);
  free(line); // error: cannot store a borrowed pointer in owned 'parameter of free' // known-fp: cannot store a borrowed pointer in owned 'parameter of free'
}
