// A borrow field whose lifetime the holder's type gives as 'static: the
// store is checked as a 'static store wherever the holder came from (a
// call's result kept in a local here), not only through a parameter.
#include <stdlib.h>
#include "lendle.h"

struct h {
  int x;
};
struct lifetimes(a) hold {
  struct h *mut(a) h;
};
struct lifetimes(a) wrap {
  struct LT(hold, a) in;
};
struct LT(hold, static) *mut(static) mystery(void);
struct LT(wrap, static) *mut(static) mystery_wrap(void);
static struct h forever;

void keeps_local(void) {
  struct h u = {1};
  struct LT(hold, static) *mut(static) x = mystery();
  x->h = &u; // expect-error: a 'static' borrow is needed here, but this one borrows local variable 'u'
}

void keeps_local_nested(void) {
  struct h u = {1};
  struct LT(wrap, static) *w = mystery_wrap();
  w->in.h = &u; // expect-error: a 'static' borrow is needed here, but this one borrows local variable 'u'
}

void keeps_global(void) {
  struct LT(hold, static) *x = mystery();
  x->h = &forever;
}
