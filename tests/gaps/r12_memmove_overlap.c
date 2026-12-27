// r12 (curl trial): memmove within one buffer (curlx_dyn_tail). memmove
// is defined for overlapping arguments; memcpy still isn't.
#include <string.h>
#include "lendle.h"

// (not a bounds test: its indexing and pointer arithmetic go unchecked)
#pragma lendle no_bounds

struct dyn {
  char *own bufr;
  size_t leng;
};
void tail(struct dyn *s, size_t trail) {
  memmove(&s->bufr[0], &s->bufr[s->leng - trail], trail);
  s->leng = trail;
}
void tail_cpy(struct dyn *s, size_t trail) {
  memcpy(&s->bufr[0], &s->bufr[s->leng - trail], trail); // expect-error: cannot borrow
  s->leng = trail;
}
