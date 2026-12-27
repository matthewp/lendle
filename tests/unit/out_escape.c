// Writes into memory the caller can see: *out = local, and borrows stored
// in nested fields of a parameter's struct (param->a.b).
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

// (not a bounds test: its indexing and pointer arithmetic go unchecked)
#pragma lendle no_bounds

void out_local(const char **out) {
  char tmp[8] = "abc";
  *out = tmp; // expect-error: storing a reference to local variable 'tmp' where the caller can see it
}

// a pointer into a parameter with *out's lifetime, or a static string:
// fine
lifetimes(a) void out_param(const char *ref(a) s, const char *ref(a) *out) { *out = s + 1; }
void out_static(const char **out) { *out = "x"; }
// unannotated, *out's pointer has a lifetime of its own (Rust's &mut &T)
void out_param_elided(const char *s, const char **out) {
  *out = s + 1; // expect-error: borrow stored through an out-parameter has lifetime '_' but the pointer it points to has lifetime '_'
}

struct lifetimes(a) view {
  const char *ref(a) p;
};
struct lifetimes(a) wrap {
  struct LT(view, a) v;
};

lifetimes(a) void deeper_local(struct LT(wrap, a) *w) {
  char tmp[8] = "abc";
  w->v.p = tmp; // expect-error: storing a reference to local variable 'tmp' where the caller can see it
}

lifetimes(a, b) void deeper_wrong(struct LT(wrap, a) *w, const char *ref(b) s) {
  w->v.p = s; // expect-error: stored borrow has lifetime 'b' but the field needs 'a'
}

lifetimes(a) void deeper_ok(struct LT(wrap, a) *w, const char *ref(a) s) { w->v.p = s; }
