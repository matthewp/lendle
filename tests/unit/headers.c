// Headers: every non-system header is checked, like the file itself;
// system headers are trusted, and libc's allocation functions have
// built-in signatures (malloc & co. return own, free takes own).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lendle.h"
#include "headers_checked.h"
#include "headers_system.h"

void libc_ok(void) {
  char *p = malloc(8);
  char *q = calloc(2, 4);
  if (!p || !q)
    exit(1);
  char *r = realloc(q, 16);
  if (!r)
    exit(1);
  char *s = strdup("x");
  free(s);
  free(r);
  free(p);
}

void libc_bad(void) {
  char *p = malloc(8);
  if (!p)
    exit(1);
  char *q = realloc(p, 16);
  if (!q)
    exit(1);
  p[0] = 0; // expect-error: use of moved value 'p'
  free(q);
  char *s = strndup("abc", 2);
  (void)s;
} // expect-error: 's' leaks

void uses_headers(void) {
  char buf[8] = "abc", other[8] = "def";
  char *e = sys_pick(buf, other); // trusted: no elision error
  hdr_upcase(other);              // expect-error: cannot borrow 'other' as mutable more than once at a time
  puts(e);
  hdr_upcase(buf);
}
