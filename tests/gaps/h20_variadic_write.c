// Arguments in the variadic part of a call are taken as read-only, but
// scanf-style functions write through them.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

void read_word(void) {
  char buf[8] = "abc";
  const char *view = buf;
  if (scanf("%7s", buf) == 1) // writes buf while view borrows it // expect-error: cannot borrow 'buf' as mutable because it is also borrowed as shared
    puts(view);
}

void read_into_shared(const char *dst) {
  sscanf("hello", "%7s", (char *)dst); // writes through a shared reference // expect-error: cannot borrow 'dst' as mutable: it is a shared reference
}
