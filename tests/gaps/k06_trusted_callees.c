// KNOWN (README: trusted callees are assumed not to keep the pointers they
// are given; only the listed libc functions own or consume).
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
  free(buf); // known-gap: cannot free 'buf' because it is borrowed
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
  (void)readdir(d); // use after close // known-gap: use of
  DIR *e = opendir(path); // never closed
  (void)e;
} // known-gap: 'e' leaks
