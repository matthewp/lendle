// r03 (curl trial): "clear" functions leave the struct valid and empty
// (curlx_dyn_free, curlx_dyn_take, Curl_safefree). `drop` moves the
// caller's fields, so a struct reached through a borrowed pointer couldn't
// be cleared and then returned. Fixed with `T *clear p`.
#include <stdlib.h>
#include "lendle.h"

struct dyn {
  char *own bufr;
  size_t len;
};
void dyn_drop(struct dyn *drop s) {
  free(s->bufr);
  s->bufr = NULL;
  s->len = 0;
}
void dyn_free(struct dyn *clear s) {
  free(s->bufr);
  s->bufr = NULL;
  s->len = 0;
}
int sethost_drop(struct dyn *enc, int bad) {
  if (bad) {
    dyn_drop(enc);
    return 1; // expect-error: 'enc->bufr' is moved out of a borrowed struct
  }
  return 0;
}
int sethost(struct dyn *enc, int bad) {
  if (bad) {
    dyn_free(enc);
    return 1;
  }
  return 0;
}
void safefree(char *own *clear pp) {
  free(*pp);
  *pp = NULL;
}
struct conn {
  char *own user;
};
void reset_user(struct conn *c, char *own u) {
  safefree(&c->user);
  c->user = u;
}
