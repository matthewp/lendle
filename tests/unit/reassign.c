// Giving a pointer variable a new value ends the loans of what it used to
// point to (Rust's NLL does the same). Found while making lendle's C
// core check itself: a loop that allocates a fresh buffer per iteration.
#include <stddef.h>
#include "lendle.h"

// (not a bounds test: its indexing and pointer arithmetic go unchecked)
#pragma lendle no_bounds

char *mut(_) advance(char *mut(_) p);
struct pool; // an arena: a struct with no region memory in it (README, Regions)
int *mut(region) get(const struct pool *ref(region) pool);
struct lifetimes(r) list { const int *ref(r) v; };

void reborrow_assign(char *mut(_) p) {
  p = advance(p);
  *p = 'x';
  p = advance(p);
  *p = 'y';
}

lifetimes(r) void fresh_per_iteration(struct LT(list, r) *mut(_) out, const struct pool *ref(r) pool) {
  for (int i = 0; i < 3; i++) {
    int *mut(r) a = get(pool);
    a[0] = i;
    out[i].v = a;
  }
}

// The old target stays borrowed through what the loan inherited.
void old_target_still_borrowed(void) {
  char buf[4] = {0}, other[4] = {0};
  char *mut(_) p = buf;
  const char *ref(_) r = p;
  p = other;
  buf[0] = 1;   // expect-error: cannot assign to 'buf[]' because it is borrowed
  (void)r[0];
  (void)p;
}
