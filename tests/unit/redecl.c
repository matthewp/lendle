// An annotated redeclaration is the signature calls are checked against,
// whether the function is the user's own or a libc function first declared
// in a system header (clang merges a C redeclaration's type with the
// earlier one's and drops the annotations on its result; lendle reads the
// type as written). For libc, the user's signature replaces the built-in
// table, except for what annotations can't say (free frees, calloc zeroes,
// malloc is fresh), which is kept when the annotations agree with it.
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

char *ref(static) getenv(const char *name);
void free(void *own p);
char *own strdup(const char *s);

struct box { char *own s; };

const char *ref(static) env(const char *n) {
  const char *v = getenv(n);
  return v;
}

const char *ref(static) env2(const char *n) { return getenv(n); }

// first declared without annotations, then with them
char *mine(const char *s);
char *ref(static) mine(const char *s);
const char *ref(static) use_mine(const char *n) { return mine(n); }

// the definition's annotations count, wherever the prototype is
char *own make(void);
char *make(void);
char *own make(void) { return strdup("x"); }
void use_make(void) {
  char *p = make();
  free(p);
}

void frees(void) {
  char *own p = strdup("a");
  free(p);
  free(p); // expect-error: double free of 'p'
}

void free_leaks(void) {
  struct box *own b = calloc(1, sizeof *b); // still zeroed: b->s is null
  if (!b)
    return;
  free(b);
  struct box *own c = malloc(sizeof *c);
  if (!c)
    return;
  c->s = strdup("x"); // still fresh: not an overwrite
  free(c); // expect-error: freeing 'c' leaks 'c->s', which it owns
}

const char *ref(static) not_static(const char *n) {
  return strchr(n, 'x'); // expect-error: returned borrow has lifetime '_' but the signature promises 'static'
}
