// Borrows through pointers stored in struct fields (found while making
// lendle's C core check itself).
#include <stddef.h>
#include "lendle.h"
#pragma lendle checked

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

// Returning a reborrow of a borrowed pointer kept in a local struct: it
// points where that pointer points, not into the local.
struct lifetimes(r) buf { char *mut(r) s; size_t n; };

lifetimes(r) const char *ref(r) view(char *mut(r) p) {
  struct LT(buf, r) b = {p, 0};
  return b.s;
}

struct arr { char s[4]; };

const char *ref(_) local_array(const char *ref(_) unused) {
  struct arr b = {{0}};
  (void)unused;
  return b.s;   // expect-error: returning a reference to local variable 'b.s'
}
