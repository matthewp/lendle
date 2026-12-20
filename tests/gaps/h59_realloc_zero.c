// h59 HOLE (libc model): since r11, realloc "takes its argument only when
// it succeeds: on NULL the old block is still yours". That isn't true for a
// size of 0: glibc frees the block and returns NULL (C17 makes it
// implementation-defined, C23 undefined). The failure branch lendle now
// *requires* ("p is still yours, free it") is then a double free, and the
// code lendle rejects (`return` without the free) is the correct one.
// Shrinking a buffer to its used length, which may be 0, is the usual way
// to get here.
// Rust: GlobalAlloc::realloc with new_size == 0 is undefined behaviour by
// contract (an unsafe fn); Vec::shrink_to_fit handles the empty case
// itself.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

// give back the unused tail of a buffer
char *own shrink(char *own buf, size_t used) {
  char *own fit = realloc(buf, used); // known-gap: realloc with a size that may be 0
  if (!fit) {
    free(buf); // "still ours": already freed when used == 0
    return NULL;
  }
  return fit;
}

int main(void) {
  char *own buf = malloc(64);
  if (!buf)
    return 1;
  size_t used = 0; // nothing was read
  char *own fit = shrink(buf, used);
  free(fit);
  return 0;
}
