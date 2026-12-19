// Giving a pointer variable a new value ends the loans of what it used to
// point to (Rust's NLL does the same). Found while making lendle's C
// core check itself: a loop that allocates a fresh buffer per iteration.
#include <stddef.h>
#include "lendle.h"
#pragma lendle checked

char *mut(_) advance(char *mut(_) p);
int *mut(region) get(const int *ref(region) pool);
struct lifetimes(r) list { const int *ref(r) v; };

void reborrow_assign(char *mut(_) p) {
  p = advance(p);
  *p = 'x';
  p = advance(p);
  *p = 'y';
}

lifetimes(r) void fresh_per_iteration(struct LT(list, r) *mut(_) out, const int *ref(r) pool) {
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
