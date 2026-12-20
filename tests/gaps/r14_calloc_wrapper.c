// r14 (curl trial): a calloc() wrapper isn't known to zero its memory, so
// a goto-fail cleanup that frees the (NULL) fields was rejected (curl:
// curl_url_dup with curl_dbg_calloc). zalloc_like says it zeroes.
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

void *own my_calloc(size_t n, size_t s);
zalloc_like void *own my_calloc2(size_t n, size_t s);
struct U {
  char *own a;
  char *own b;
};
void ufree(struct U *drop u) {
  free(u->a);
  free(u->b);
}
struct U *own dup_plain(const struct U *in) {
  struct U *own u = my_calloc(1, sizeof(*u));
  if (!u)
    return NULL;
  u->a = strdup(in->a);
  if (!u->a)
    goto fail;
  return u; // expect-error: cannot move 'u' while 'u->b' is moved out or uninitialized
fail:
  ufree(u); // expect-error: use of uninitialized owned pointer
  free(u);
  return NULL;
}
struct U *own dup(const struct U *in) {
  struct U *own u = my_calloc2(1, sizeof(*u));
  if (!u)
    return NULL;
  u->a = strdup(in->a);
  if (!u->a)
    goto fail;
  return u;
fail:
  ufree(u);
  free(u);
  return NULL;
}
