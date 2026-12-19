// strchr, memchr and friends take const char * and return char *. The
// result can be written through, even though it came from a shared borrow.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

// (a) write through a shared parameter
void clobber(const char *s) {
  char *x = strchr(s, 'x');
  if (x)
    *x = 'y'; // expect-error: cannot assign through shared reference '*x'
}

// (b) write while another shared borrow of the same buffer is alive
void clobber_while_viewed(void) {
  char buf[8] = "hello";
  const char *view = buf;
  char *x = strchr(buf, 'h'); // known-gap: cannot borrow 'buf' as mutable because it is also borrowed as shared
  if (x)
    *x = 'J';
  puts(view);
}

// (c) without a local in between
void clobber_direct(const char *s, size_t n) {
  *(char *)memchr(s, 'x', n) = 'y'; // expect-error: cannot assign through shared reference
  strrchr(s, 'x')[0] = 'y'; // expect-error: cannot assign through shared reference
}
