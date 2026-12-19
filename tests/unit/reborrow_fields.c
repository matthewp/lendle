// Borrows through pointers stored in struct fields (found while making
// bc-check's C core check itself).
#include <stddef.h>
#include "borrow.h"
#pragma bc checked

struct table { int vals[4]; };

// A borrow of data behind a shared reference depends only on that
// reference, so using the struct that holds the reference mutably is fine
// (Rust's NLL agrees).
struct lifetimes(r) ctx { const struct table *ref(r) tab; int x; };
lifetimes(r) void touch(struct LT(ctx, r) *mut(_) c);

lifetimes(r) int through_shared(struct LT(ctx, r) *mut(_) c) {
  const int *ref(_) v = &c->tab->vals[1];
  touch(c);
  c->x = 2;
  return *v;
}

lifetimes(r) void both_args(struct LT(ctx, r) *mut(_) c, const int *ref(_) v);
lifetimes(r) void call_with_both(struct LT(ctx, r) *mut(_) c) {
  both_args(c, &c->tab->vals[0]);
}

// Through a mut reference the data can change, so it still conflicts.
struct lifetimes(r) mctx { struct table *mut(r) tab; };
lifetimes(r) void mtouch(struct LT(mctx, r) *mut(_) c);

lifetimes(r) int through_mut(struct LT(mctx, r) *mut(_) c) {
  const int *ref(_) v = &c->tab->vals[1];
  mtouch(c);   // expect-error: cannot borrow '*c' as mutable because it is also borrowed as shared
  return *v;
}
