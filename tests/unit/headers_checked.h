// A plain (non-system) header: checked like any other file.
#pragma once
#include <stdlib.h>

// (not a bounds test: its indexing and pointer arithmetic go unchecked)
#pragma lendle no_bounds

static inline void hdr_upcase(char *s) {
  for (; *s; s++)
    if (*s >= 'a' && *s <= 'z')
      *s = (char)(*s - 32);
}

static inline void hdr_leak(void) {
  char *p = malloc(4);
  (void)p;
} // expect-error: 'p' leaks

char *hdr_longer(char *a, char *b); // expect-error: cannot infer which parameter
