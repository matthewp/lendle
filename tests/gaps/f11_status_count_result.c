// f11 FALSE POSITIVE: a callee that returns a count on success and -1 on
// error, the same convention seen from inside. `return (ssize_t)n;` isn't
// a constant, so the return "may succeed or fail" and the on_ok
// out-parameter it just filled is reported as set on a failing return.
// The checker has no fact that n (a size_t, or a value tested >= 0) isn't
// -1, and no annotation states it. Only returns of constants, NULL or a
// forwarded status classify.
// Rust: Ok(n) is a success by construction.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include "lendle.h"

// (not a bounds test: its indexing and pointer arithmetic go unchecked)
#pragma lendle no_bounds

// the number of bytes read, or -1
ok_unless(-1) ssize_t slurp(const char *path, char *own *uninit on_ok out) {
  FILE *own f = fopen(path, "r");
  if (!f)
    return -1;
  char *own buf = malloc(4096);
  if (!buf) {
    fclose(f);
    return -1;
  }
  size_t n = fread(buf, 1, 4096, f);
  fclose(f);
  *out = buf;
  return (ssize_t)n; // a count: a success (FIXED in the restructure)
}

int main(int argc, char **argv) {
  char *own text;
  ssize_t n = slurp(argc > 1 ? argv[1] : "/etc/hostname", &text);
  if (n == -1)
    return 1;
  fwrite(text, 1, (size_t)n, stdout);
  free(text);
  return 0;
}
