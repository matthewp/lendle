// KNOWN (README: one pointer level; index-insensitive; dogfooding #10).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

// (not a bounds test: its indexing and pointer arithmetic go unchecked)
#pragma lendle no_bounds

void array_leak(void) {
  char *own arr[2] = {strdup("a"), strdup("b")};
  (void)arr;
} // both leak, nothing reported // known-gap: leaks

void inner_leak(void) {
  char **list = malloc(2 * sizeof *list);
  if (!list)
    return;
  list[0] = strdup("a");
  list[1] = strdup("b");
  free(list); // the strings leak // known-gap: leaks
}
