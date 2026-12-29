// m03 KNOWN (docs/core.md, "Calls lendle can't see"): a pointer a library
// function returns is taken as it comes. Lendle can't tell an allocation
// the caller must free (h_escape's, freed with h_free) from a borrow, so
// an early return that leaks it goes unseen. It may borrow from the
// arguments, so passing it to h_free (which may keep what it is given)
// needs an unsafe statement. Redeclaring both (char *own h_escape(...),
// void h_free(void *own p)) makes it an owner, as stubs/ does for real
// libraries.
#include <stdio.h>
#include "lendle.h"
#include "m_lib.h"

int show(HANDLE *h, const char *s, int quiet) {
  char *e = h_escape(h, s, 0);
  if (!e)
    return -1;
  if (quiet)
    return 0; // known-gap: 'e' leaks
  puts(e);
  unsafe h_free(e);
  return 0;
}
