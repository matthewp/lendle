// k11 FIXED: a pointer to a holder (pw = &literal) whose field may point
// to either of two structs: what pw->h->s names is now resolved through
// both steps (pw -> the literal, the literal's h -> u or v), so the drop
// marks both and the duty stays on the path as written (pw), checked when
// pw goes out of scope. The literal's own missing scope end (h18, b08) is
// still open.
//
// k11 KNOWN variant, silent (h18 / b08: a compound literal's lifetime
// isn't ended): a put-back obligation parked on a compound literal is
// never collected.
//
// A drop or free through a held pointer that may point to either of two
// structs stays on the path as written and must be put back "before the
// holder changes or goes out of scope" (h60 (h), unit/field_alias.c
// `either`). When the holder is a compound literal there is no scope end
// lendle acts on, so the obligation evaporates and neither original is
// marked: both are then freed by their owner, one of them twice.
// The same holder as a named local is an error on all three lines.
//
// Rust: E0507 (cannot move out of `*w.h` which is behind a mutable
// reference); a temporary's scope is as well defined as a local's.
// Listed: h18 (b, c) and b08 (c) are the same missing scope end, for a
// borrow of the literal and for an owner in it. This adds: for an
// obligation on it.
// Cause: the front end gives a compound literal a place without a scope
// exit (IR has no storage-dead for it before the function's end), and
// check_moved_through() at function exit walks variables only.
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
static void h_drop(struct h *drop p) { free(p->s); }

static void literal_holder(int c) {
  struct h v, u;
  v.s = strdup("v");
  u.s = strdup("u");
  struct hold *pw = &(struct hold){c ? &u : &v};
  h_drop(pw->h); // drops one of them
  free(v.s);     // one of these two is a double free // expect-error: use of moved value 'v.s'
  free(u.s);     // expect-error: use of moved value 'u.s'
} // expect-error: 'pw->h->s' is moved out of a borrowed struct and not replaced

// for contrast: a named holder
static void local_holder(int c) {
  struct h v, u;
  v.s = strdup("v");
  u.s = strdup("u");
  struct hold w = {c ? &u : &v};
  h_drop(w.h);
  free(v.s); // expect-error: use of moved value 'v.s'
  free(u.s); // expect-error: use of moved value 'u.s'
} // expect-error: 'w.h->s' is moved out of a borrowed struct and not replaced

int main(int argc, char **argv) {
  (void)argv;
  if (argc < 3)
    literal_holder(argc - 1);
  else
    local_holder(argc - 3);
  return 0;
}
