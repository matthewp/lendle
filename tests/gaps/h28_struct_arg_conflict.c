// "Two arguments of one call can't conflict" only looks at pointers passed
// directly. A borrow carried inside a struct argument (by value or by
// pointer), or behind a pointer to a pointer, is missed when that variable
// isn't used again after the call.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

// (not a bounds test: its indexing and pointer arithmetic go unchecked)
#pragma lendle no_bounds

struct sb {
  char *own data;
  size_t len;
};
struct lifetimes(a) view {
  const char *ref(a) p;
  size_t n;
};

lifetimes(a) struct LT(view, a) sb_view(const struct sb *ref(a) b) {
  return (struct LT(view, a)){b->data, b->len};
}

// appends v to b; may realloc b->data, which v may point into
void sb_append_view(struct sb *b, struct LT(view, _) v) {
  char *bigger = realloc(b->data, b->len + v.n + 1);
  if (!bigger)
    exit(1);
  memcpy(bigger + b->len, v.p, v.n); // v.p dangles if it pointed into b
  b->data = bigger;
  b->len += v.n;
  b->data[b->len] = 0;
}
void sb_append_viewp(struct sb *b, const struct LT(view, _) *v) { sb_append_view(b, *v); }
void sb_append_strp(struct sb *b, const char **s) { sb_append_view(b, (struct LT(view, _)){*s, strlen(*s)}); }
void sb_append(struct sb *b, const char *s) { sb_append_strp(b, &s); }

// (a) a view of b, passed by value together with b
void append_self(struct sb *b) {
  struct LT(view, _) v = sb_view(b);
  sb_append_view(b, v); // expect-error: cannot borrow '*b' as mutable because another argument of the same call borrows it
}

// (b) the same, nested in one expression
void append_self_nested(struct sb *b) { sb_append_view(b, sb_view(b)); } // expect-error: cannot borrow '*b' as mutable because another argument of the same call borrows it

// (c) the view passed by pointer
void append_self_ptr(struct sb *b) {
  struct LT(view, _) v = sb_view(b);
  sb_append_viewp(b, &v); // expect-error: cannot borrow '*b' as mutable because another argument of the same call borrows it
}

// (d) a pointer to a pointer into b
void append_self_pp(struct sb *b) {
  const char *s = b->data;
  sb_append_strp(b, &s); // expect-error: cannot borrow '*b' as mutable because another argument of the same call borrows it
}

// for comparison, the plain pointer is rejected (BUG_PLAIN):
//   error: cannot borrow '*b' as mutable because another argument of the same call borrows it
#ifdef BUG_PLAIN
void append_self_plain(struct sb *b) {
  const char *s = b->data;
  sb_append(b, s); // expect-error(BUG_PLAIN): cannot borrow '*b' as mutable because another argument of the same call borrows it
}
#endif
