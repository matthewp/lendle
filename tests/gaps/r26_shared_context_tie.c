// r26 (third and curl trials): the context object, `f(d, d->x)`. Passing
// a struct and a borrow of one of its fields to one call is still an
// error when either side may write; a shared tie, `const T *ref(d) x`,
// says the callee only reads x while it has d, and lets it through.
#include "lendle.h"

struct ctx { char *own x; int n; };
void ctx_plain(struct ctx *d, const char *x);
void ctx_mut(struct ctx *d, char *mut(d) x);
void ctx_ref(const struct ctx *d, const char *ref(d) x);
int ctx_ref_mutd(struct ctx *d, const char *ref(d) x);

void calls(struct ctx *d) {
  ctx_plain(d, d->x); // expect-error: cannot borrow '*d' as mutable because another argument of the same call borrows it
  ctx_mut(d, d->x); // expect-error: cannot borrow '*d' as mutable more than once in the same call // expect-error: cannot borrow '*d->x' as mutable more than once in the same call
  ctx_ref(d, d->x);
  ctx_ref_mutd(d, d->x);
}

// the callee may read x but not write through d while it holds x
int ctx_ref_mutd(struct ctx *d, const char *ref(d) x) {
  d->n = 1; // expect-error: cannot assign to 'd->n' because it is borrowed
  return x[0];
}
