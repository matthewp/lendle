// c10 (cgull trial, false positive 5, still open): a pointer that owns its
// memory only sometimes (a small-buffer optimisation, Rust's Cow):
// `buf = n < sizeof stack ? stack : malloc(n); ... if (buf != stack)
// free(buf);`. Lendle has no "owned or borrowed" pointer. In cgull: 1 site
// (cg_conn_vprintf), in an unsafe block, which is a fine answer here.
#include <stdio.h>
#include <stdlib.h>
#include "lendle.h"

void put(const char *s, size_t n);

void emit(const char *s, size_t n) {
  char stack[64];
  char *own buf = n < sizeof stack ? stack : malloc(n + 1); // known-fp: cannot store a borrowed pointer in owned 'buf'
  if (!buf)
    return;
  snprintf(buf, n + 1, "%s", s);
  put(buf, n);
  if (buf != stack)
    free(buf);
} // known-fp: 'buf' may leak
