// f26 OPEN (known-fp kept): accepting the swap soundly needs a "moved
// out" state for a mut(a) borrow field read through a borrowed holder (t =
// b->front takes the reference, b->front must be refilled before b is
// used or the function returns), the same missing state as h57 (borrowed
// fields of an uninit struct). Until then the workaround is a ref(a)
// field, a local holder, or unsafe.
//
// f26 FALSE POSITIVE: swapping two borrowed pointers held in a struct
// the function only borrows (front/back buffers, current/previous row).
//
//     char *t = b->front; b->front = b->back; b->back = t;
// "stored borrow has lifetime '_' but the field needs 'a'", twice.
// Reading a `mut(a)` field through `b` gives a reborrow that lives only
// as long as `b`'s own borrow (right: Rust does the same for
// `let t = &mut *b.front`), and that shorter borrow can't be stored back
// into a field that needs `a`. In Rust the swap is written
// `std::mem::swap(&mut b.front, &mut b.back)`, which moves the two
// references without reborrowing them. C has no other way to say
// "move this reference out and put another in" than the temporary, so
// there is no accepted spelling at all; even `b->front = b->back;` is
// refused. With `ref(a)` fields (shared, copyable) the same code is
// accepted, and so is the swap on a local struct.
//
// Rust: accepted (f26_swap_borrowed_fields.rs).
// Matrix: `held_*` moves pointers into holders from locals and
// parameters. Missing: a `mut(a)` field moved to a sibling field (or to
// the same field of another struct with the same lifetime) through a
// borrowed holder: assignment, three-step swap, rotate.
// Likely cause: core/analyze.c reads of a mut field through a parameter
// reborrow (inherited()/through a `mut` deref), so the value carries the
// parameter's own loan rather than the field's lifetime `a`; the store
// check (StoreLt) then compares '_' with 'a'. A read of a mut(a) field
// whose value is immediately stored into a place of the same struct
// lifetime, with the source overwritten before the function returns,
// is a move of the reference (Rust's two-phase swap), not a reborrow.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

struct lifetimes(a) bufs {
  char *mut(a) front;
  char *mut(a) back;
};
struct lifetimes(a) views {
  const char *ref(a) front;
  const char *ref(a) back;
};

lifetimes(a) static void flip(struct LT(bufs, a) *b) {
  char *t = b->front;
  b->front = b->back; // known-fp: stored borrow has lifetime '_' but the field needs 'a'
  b->back = t;        // known-fp: stored borrow has lifetime '_' but the field needs 'a'
}

// accepted: shared borrows, and a local holder
lifetimes(a) static void flip_views(struct LT(views, a) *b) {
  const char *t = b->front;
  b->front = b->back;
  b->back = t;
}
static void flip_local(char *x, char *y) {
  struct bufs b = {x, y};
  char *t = b.front;
  b.front = b.back;
  b.back = t;
  b.front[0] = '!';
}

int main(void) {
  char one[8] = "one", two[8] = "two";
  struct bufs b = {one, two};
  flip(&b);
  printf("%s %s\n", b.front, b.back);
  struct views v = {"left", "right"};
  flip_views(&v);
  printf("%s %s\n", v.front, v.back);
  flip_local(one, two);
  printf("%s %s\n", one, two);
  return 0;
}
