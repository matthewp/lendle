// r04 (curl trial, mutation M5): a take() that forgets to NULL the field
// passed with `drop`, though curl's callers keep using the dynbuf. With
// `clear`, the callee must leave the field NULL.
#include <stdlib.h>
#include "lendle.h"

struct dyn {
  char *own bufr;
  size_t len;
};
char *own dyn_take_drop(struct dyn *drop s) {
  char *own p = s->bufr;
  s->len = 0;
  return p; // fine for drop: the caller may not use s again
}
char *own dyn_take(struct dyn *clear s) {
  char *own p = s->bufr;
  /* BUG: s->bufr = NULL; missing */
  s->len = 0;
  return p; // expect-error: 's->bufr' is freed or moved out but not set to NULL when the function returns, but 's' is a clear parameter
}
