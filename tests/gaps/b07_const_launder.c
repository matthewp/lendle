// b07 BYPASS (h13, fixed): the `char *` that strchr & co. return for a `const char *`
// argument can still be written through in several ways.
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

// (not a bounds test: its indexing and pointer arithmetic go unchecked)
#pragma lendle no_bounds

// (a) *q++ = ..., the usual "cut here and step over" idiom
static void cut(const char *s) {
  char *q = strchr(s, '=');
  if (q)
    *q++ = '\0'; // expect-error: cannot assign through shared reference
}
// (b) parked in an array element first
static void cut_b(const char *s) {
  char *t[1];
  t[0] = strchr(s, '='); // expect-error: cannot borrow the result of 'strchr' as mutable: it is a shared reference
  t[0][0] = '\0'; // (reported where the shared result is parked in the mutable slot)
}
// (c) strtol's end pointer points into the const string
static void cut_c(const char *s) {
  char *end;
  strtol(s, &end, 10);
  *end = '\0'; // expect-error: cannot assign through shared reference
}
// (d) through a pointer to the pointer
static void cut_d(const char *s) {
  char *q = strpbrk(s, "=");
  char **pq = &q;
  **pq = '\0'; // expect-error: cannot assign through shared reference
}
// (e) lookalikes that aren't in the table: index, rindex, basename
static void cut_e(const char *s) {
  char *q = index(s, '=');
  if (q)
    *q = '\0'; // expect-error: cannot assign through shared reference
}

int main(int argc, char **argv) {
  (void)argv;
  static const char cfg[] = "12=value"; // in read-only memory
  switch (argc) {
  case 1: cut(cfg); break;
  case 2: cut_b(cfg); break;
  case 3: cut_c(cfg); break;
  case 4: cut_d(cfg); break;
  default: cut_e(cfg); break;
  }
  puts(cfg);
  return 0;
}
