// r01 (curl trial): a callee that frees on failure (curlx_dyn_add* and
// many curl helpers; ~10 sites in urlapi.c `if(curlx_dyn_add(&b, x))
// return OOM;`). Lendle reported a leak on the error return. Fixed by
// ok_if(0) and `struct dyn *clear on_err s`: on failure the buffer is
// cleared.
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

// (not a bounds test: its indexing and pointer arithmetic go unchecked)
#pragma lendle no_bounds

struct dyn {
  char *own bufr;
  size_t len;
};
void dyn_init(struct dyn *uninit s) {
  s->bufr = NULL;
  s->len = 0;
}
void dyn_free(struct dyn *clear s) {
  free(s->bufr);
  s->bufr = NULL;
}
ok_if(0) int dyn_add(struct dyn *clear on_err s, const char *str);
char *own dyn_take(struct dyn *clear s) {
  char *own p = s->bufr;
  s->bufr = NULL;
  return p;
}

char *own build(const char *a, const char *b) {
  struct dyn d;
  dyn_init(&d);
  if (dyn_add(&d, a))
    return NULL;
  if (dyn_add(&d, b))
    return NULL;
  return dyn_take(&d);
}

// the old declaration: a leak on the error return, as its signature says
// (by design: without on_err nothing says the callee freed it)
int dyn_add_old(struct dyn *s, const char *str);
char *own build_old(const char *a) {
  struct dyn d;
  dyn_init(&d);
  if (dyn_add_old(&d, a))
    return NULL; // expect-error: 'd.bufr' leaks
  return dyn_take(&d);
}

// the callee
ok_if(0) int dyn_add_impl(struct dyn *clear on_err s, const char *str) {
  size_t n = strlen(str);
  char *own p = realloc(s->bufr, s->len + n + 1);
  if (!p) {
    free(s->bufr);
    s->bufr = NULL;
    return 1;
  }
  s->bufr = p;
  memcpy(s->bufr + s->len, str, n + 1);
  s->len += n;
  return 0;
}
ok_if(0) int dyn_add_leaky(struct dyn *clear on_err s, const char *str) {
  size_t n = strlen(str);
  char *own p = realloc(s->bufr, s->len + n + 1);
  if (!p)
    return 1; // expect-error: 's->bufr' still holds an owned pointer when the function returns, but 's' is a clear parameter
  s->bufr = p;
  memcpy(s->bufr + s->len, str, n + 1);
  s->len += n;
  return 0;
}
