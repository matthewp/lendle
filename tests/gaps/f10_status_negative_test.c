// f10 FALSE POSITIVE: the POSIX convention "-1 on error" tested the POSIX
// way. With ok_unless(-1), `if (n < 0) return;` leaves both outcomes on the
// error branch (a negative value needn't be -1), so the out-parameter
// "leaks" there. `n == -1` works; `n < 0` is what most C code writes. The
// other branch is understood (n >= 0 can't be -1).
// There is no way to say "succeeds when the result is >= 0".
// Rust: match on Result; no numeric convention to get wrong.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include "lendle.h"

// (not a bounds test: its indexing and pointer arithmetic go unchecked)
#pragma lendle no_bounds

// the number of bytes read, or -1
ok_unless(-1) ssize_t slurp(const char *path, char *own *uninit on_ok out);

int show(const char *path) {
  char *own text;
  ssize_t n = slurp(path, &text);
  if (n < 0)
    return -1;
  fwrite(text, 1, (size_t)n, stdout);
  free(text);
  return 0;
}

int main(int argc, char **argv) { return show(argc > 1 ? argv[1] : "/etc/hostname") ? 1 : 0; }

unsafe ok_unless(-1) ssize_t slurp(const char *path, char *own *uninit on_ok out) {
  FILE *f = fopen(path, "r");
  if (!f)
    return -1;
  char *buf = malloc(4096);
  size_t n = buf ? fread(buf, 1, 4096, f) : 0;
  fclose(f);
  if (!buf)
    return -1;
  *out = buf;
  return (ssize_t)n;
}
