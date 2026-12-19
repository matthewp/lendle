// Marked as a system header, so it is trusted and not checked, like
// <stdlib.h>: no errors for the several-inputs result or the double free.
#pragma once
#pragma clang system_header
#include <stdlib.h>

char *sys_pick(char *a, char *b);

static inline void sys_bad(void) {
  char *p = malloc(4);
  free(p);
  free(p);
}
