// BY DESIGN: an unsafe function's body isn't checked and its signature is
// trusted as written, so a signature that lies moves the bug to the caller.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

static char *own g_buf;

// frees a parameter its signature says is only borrowed
unsafe void scrub(char *p) { free(p); }

// returns a pointer with no input to borrow from: callers see a plain
// pointer that borrows nothing
unsafe char *peek(void) { return g_buf; }

void caller(void) {
  char *p = strdup("x");
  if (!p)
    return;
  scrub(p);
  free(p); // double free: lendle trusts scrub's signature

  char *v = peek();
  free(g_buf);
  g_buf = NULL;
  puts(v); // use after free: nothing ties v to g_buf
}
