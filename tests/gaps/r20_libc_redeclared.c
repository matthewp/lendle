// r20 (third trial): a project header redeclares strcpy and strcat, with
// no annotations, to mark them deprecated. A file includes it before
// <string.h>, so the first declaration was the project's, and lendle took the
// functions for user code with an unannotated pointer result ("cannot
// infer which parameter ... borrows from"). An unannotated redeclaration
// of a function some system header declares changes nothing now. And
// malloc_usable_size only reads its argument (a shared borrow), so a
// cursor into the block may stay live across it.
char *strcpy(char *restrict dest, const char *src) __attribute__((deprecated("use a bounded copy")));
#include <string.h>
#include <stdlib.h>
#include <malloc.h>
#include "lendle.h"

// (not a bounds test: its indexing and pointer arithmetic go unchecked)
#pragma lendle no_bounds
char *strcat(char *restrict dest, const char *restrict src) __attribute__((deprecated("use a bounded copy")));

#pragma GCC diagnostic ignored "-Wdeprecated-declarations"

size_t greet(char *buf) {
  strcpy(buf, "hello");
  strcat(buf, ", world");
  return strlen(buf);
}

size_t room(char *own p) {
  char *q = p + 1;
  size_t n = malloc_usable_size(p) + (size_t)q[0];
  free(p);
  return n;
}

// still rejected: the cursor writes after the shared use
size_t room_write(char *own p) {
  char *q = p + 1;
  size_t n = malloc_usable_size(p); // expect-error: cannot borrow 'p[]' as shared because it is also borrowed as mutable
  q[0] = 0;
  free(p);
  return n;
}
