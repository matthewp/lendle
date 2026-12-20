// c04 (cgull trial, Lendle bug 4): annotated redeclarations were ignored,
// although the README said they override the libc table and the defaults.
// In C, clang gives a redeclaration the type merged with the earlier
// declaration's, which drops the sugar the result's annotations live in;
// lendle now reads the type as written. cgull worked around it with a
// one-line unsafe wrapper, env(), used at 17 call sites.
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

char *ref(static) getenv(const char *name);
char *own strdup(const char *s);

const char *ref(static) c(const char *n) {
  const char *v = getenv(n);
  return v;
}

char *mine(const char *s);
char *ref(static) mine(const char *s);
const char *ref(static) d(const char *n) { return mine(n); }

void e(void) {
  char *p = strdup("x");
} // expect-error: 'p' leaks
