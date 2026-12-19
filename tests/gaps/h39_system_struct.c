// h39 HOLE (fixed): a struct from a system header with pointer fields (struct iovec) keeps
// the borrow when a field is assigned, but not through an initializer list, a
// compound literal, or a return by value.
#include <stdio.h>
#include <string.h>
#include <sys/uio.h>
#include "lendle.h"

// (a) returns a struct that points at a local
static struct iovec header(void) {
  char hdr[16] = "HDR\n";
  struct iovec v = {hdr, 4};
  return v; // expect-error: returning a reference to local variable 'hdr'
}

int main(int argc, char **argv) {
  (void)argv;
  struct iovec v;
  if (argc > 1)
    v = header();
  else {
    char buf[16] = "body\n";
    v = (struct iovec){buf, 5}; // (b) compound literal: no borrow of buf recorded
  } // expect-error: 'buf' does not live long enough
  writev(1, &v, 1);             // buf / hdr is gone
  return ((char *)v.iov_base)[0] == 'x';
}
