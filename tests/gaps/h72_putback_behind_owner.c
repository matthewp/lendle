// h72 FIXED: the put-back duty follows the holder. A take through a
// borrowed pointer under an owned (or by-value) holder must be put back
// before the holder is freed, returned or leaves as a by-value parameter:
// free(o), return o and the closing brace are errors (the markers moved
// from the take to there).
//
// h72 HOLE (silent; bug in existing logic, older than the alias round):
// the duty to put back a field freed through a borrow is lost when the
// borrow is itself reached through an owner, or sits in a by-value
// struct parameter.
//
// A field freed or dropped through a pointer whose target lendle doesn't
// know exactly (`w.h->s` with w.h unknown) "must be put back through it
// before the pointer changes or goes out of scope" (docs/core.md,
// moved_through). For a local holder that is enforced:
//     struct hold w = mk(&u); free(w.h->s);  }   // error at the brace
// It is not enforced when
//   (a) the holder is on the heap:      free(o->h->s); free(o);
//   (b) ...or is given away:            free(o->h->s); return o;
//   (c) the holder is a by-value param: void f(struct hold w) { free(w.h->s); }
//   (d) ...or a nested by-value param:  void f(struct outer o) { free(o.in.h->s); }
//   (e) the same with a `drop` effect:  h_drop(o->h); free(o);
// In each, the struct the pointer leads to (the caller's `u`) keeps its
// field as "still owned" and is freed again by its owner: a double free
// with no diagnostic. (a) and (e) are what any heap-allocated context
// that borrows its target does in a destructor that forgets to clear.
//
// Rust: E0507, cannot move out of `o.h.s` which is behind a mutable
// reference (the free itself is refused; there is nothing to put back).
// Matrix: `held_heap` (a heap holder) is crossed with the ownership
// primitives only for an *exact* pointer (`o->h = &v`), where the move is
// carried to v. Missing: a holder whose pointer is unknown (a call's
// result, a parameter) x heap / by-value parameter / returned.
// Cause: core/analyze.c moved_through() looks only at the FIRST pointer
// on the path (`o` in `o->h->s`): it is owned, so the place is treated
// as part of what `o` owns and no obligation is recorded, although the
// second pointer (`o->h`) is a borrow. check_fields() at free(o) then
// walks only what o owns and never sees `o->h->s`. For (c)/(d),
// check_moved_through() runs at scope ends and reassignments of locals,
// not at the return of a by-value parameter.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

struct h {
  char *own s;
};
struct lifetimes(a) hold {
  struct h *mut(a) h;
};
struct lifetimes(a) outer {
  struct LT(hold, a) in;
  int k;
};

static void h_drop(struct h *drop p) { free(p->s); }

lifetimes(a) static struct LT(hold, a) *own hold_new(struct h *mut(a) x) {
  struct LT(hold, a) *own o = malloc(sizeof *o);
  if (!o)
    exit(1);
  o->h = x;
  return o;
}

// (a) a "destructor" that frees what the holder only borrows
static void hold_free(struct hold *own o) {
  free(o->h->s);
  free(o); // expect-error: is moved out of a borrowed struct and not replaced before
}

// (b) the holder leaves with a dangling field behind it
static struct hold *own hold_reset(struct hold *own o) {
  free(o->h->s);
  return o; // expect-error: is moved out of a borrowed struct and not replaced before
}

// (c) (d) by-value holders
static void byval(struct hold w) {
  free(w.h->s);
} // expect-error: is moved out of a borrowed struct and not replaced
static void byval_nested(struct outer o) {
  free(o.in.h->s);
} // expect-error: is moved out of a borrowed struct and not replaced

// (e) a drop effect
static void hold_drop(struct hold *own o) {
  h_drop(o->h);
  free(o); // expect-error: is moved out of a borrowed struct and not replaced before
}

// for contrast: the same through a local holder is an error
static void local_holder(struct h *u) {
  struct hold *own o = hold_new(u);
  struct hold w = *o;
  free(o);
  free(w.h->s);
} // expect-error: 'w.h->s' is moved out of a borrowed struct and not replaced

int main(int argc, char **argv) {
  (void)argv;
  struct h u;
  u.s = strdup("u");
  switch (argc) {
  case 1: hold_free(hold_new(&u)); break;
  case 2: free(hold_reset(hold_new(&u))); break;
  case 3: {
    struct hold w = {&u};
    byval(w);
    break;
  }
  case 4: {
    struct outer o = {{&u}, 0};
    byval_nested(o);
    break;
  }
  case 5: hold_drop(hold_new(&u)); break;
  default: local_holder(&u); break;
  }
  free(u.s); // double free: lendle still thinks u.s is u's
  return 0;
}
