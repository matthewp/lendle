// r11 (curl trial): realloc failure leaves the old block allocated
// (dyn_nappend). Lendle modelled realloc as always taking its argument.
// Now realloc (and realloc_like) take it only when they return non-NULL.
#include <stdlib.h>
#include "lendle.h"

struct dyn {
  char *own bufr;
  size_t allc;
};
int grow(struct dyn *s, size_t a) {
  char *own p = realloc(s->bufr, a);
  if (!p) {
    free(s->bufr);
    s->bufr = NULL;
    return 1;
  }
  s->bufr = p;
  s->allc = a;
  return 0;
}
int grow_keep(struct dyn *s, size_t a) {
  char *own p = realloc(s->bufr, a);
  if (!p)
    return 1; // s->bufr is untouched
  s->bufr = p;
  s->allc = a;
  return 0;
}
int grow_leak(struct dyn *s, size_t a) {
  s->bufr = realloc(s->bufr, a); // expect-error: assigning to 's->bufr' leaks the owned pointer it held
  return s->bufr == NULL;
}
void grow_moved(struct dyn *s, size_t a) {
  char *own p = realloc(s->bufr, a);
  if (!p)
    abort();
  free(s->bufr); // expect-error: use of moved value 's->bufr'
  s->bufr = p;
}
