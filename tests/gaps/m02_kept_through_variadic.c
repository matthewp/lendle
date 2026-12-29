// m02 FIXED (boundaries): a library's variadic setter keeps the pointer it
// is given (an HTTP client's POSTFIELDS) until the transfer, and it was
// trusted to only borrow it. Now a pointer passed in the `...` of a
// function lendle has no contract for is kept: the owner moves in, so
// freeing it before the transfer is an error. (Freeing it after the
// handle is cleaned up is correct C that lendle can't tell apart: pass it
// as a raw pointer, which lendle doesn't track, as post_after does.)
#include <stdlib.h>
#include <string.h>
#include "lendle.h"
#include "m_lib.h"

void post(HANDLE *h, const char *body) {
  char *buf = strdup(body);
  if (!buf)
    return;
  h_setopt(h, OPT_POSTFIELDS, buf);
  free(buf); // expect-error: use of moved value 'buf'
  h_perform(h);
}

void post_local(HANDLE *h) {
  char buf[32] = "a=1";
  h_setopt(h, OPT_POSTFIELDS, buf); // expect-error: 'h_setopt' may keep the pointers passed in its '...'
  h_setopt(h, OPT_TIMEOUT, 10L);
  h_setopt(h, OPT_URL, "https://example.com/");
  h_perform(h);
}

void post_after(const char *body) {
  HANDLE *h = h_init();
  char *own buf = strdup(body);
  if (!buf)
    return;
  char *raw r = (char *raw)buf;
  unsafe h_setopt(h, OPT_POSTFIELDS, r);
  h_perform(h);
  h_cleanup(h);
  unsafe free(r);
}
