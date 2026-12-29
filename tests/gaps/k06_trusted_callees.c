// k06 FIXED: a callee lendle can't check may keep a pointer it is given
// unless it is a C library function that doesn't (strtok does: the owner
// moves in, as into any function that may keep it), and opendir/closedir
// are in the table (docs/core.md, "Calls lendle can't see").
// KNOWN before (README: trusted callees were assumed not to keep the
// pointers they are given; only the listed libc functions owned or
// consumed).
#define _DEFAULT_SOURCE
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

// strtok keeps its argument in static storage
void stale_strtok(void) {
  char *buf = strdup("a b");
  if (!buf)
    return;
  char *t = strtok(buf, " ");
  (void)t;
  free(buf); // expect-error: use of moved value 'buf'
  t = strtok(NULL, " "); // walks the freed buffer
  if (t)
    puts(t);
}

// opendir/closedir (popen/pclose, getaddrinfo/freeaddrinfo, ...) are not in
// the table: no leak check, no use-after-close
void dir_misuse(const char *path) {
  DIR *d = opendir(path);
  if (!d)
    return;
  closedir(d);
  (void)readdir(d); // use after close // expect-error: use of
  DIR *e = opendir(path); // never closed
  (void)e;
} // expect-error: 'e' leaks
