// c08 (cgull trial, diagnostic wording): moving an unannotated global into
// an own parameter said "cannot take ownership of a pointer returned by
// unannotated '?'", and a shared call result lent mutably said "cannot
// borrow 'decode' as mutable", naming the function for its result.
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

static void *own grow(void *own p, size_t n) { p = realloc(p, n); if (!p) abort(); return p; }
static int *items;
static int *own oitems;
void a(void) { items = grow(items, 8); } // expect-error: cannot take ownership of an unannotated pointer (a global needs 'own' in its declaration
void b(void) { oitems = grow(oitems, 8); }

const char *decode(const char *s);
void upcase(char *s);
void c(const char *in) {
  char *t[1];
  t[0] = strchr(in, '='); // expect-error: cannot borrow the result of 'strchr' as mutable: it is a shared reference
  upcase(t[0]);
}
