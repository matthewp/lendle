// k10 FIXED (fail closed): a borrow stored through a pointer whose target
// isn't known exactly, but which may point into memory the caller can see
// (it holds a parameter's loan, or is a void * parameter), must not be
// this function's: a local's address or memory of a region opened here is
// an error, as through the parameter itself. (The field lifetime is lost
// on such a path, so another parameter's borrow is still not compared.)
//
// k10 KNOWN, but silent (README: "Writes into caller-visible memory are
// only partly checked"): a local's address stored into the caller's
// struct is caught through the parameter itself and through an *exact*
// alias of it. Through any pointer whose target lendle only knows
// roughly, the store is not checked and nothing says so.
//
//   (a) a list walked with a cursor       for (n = head; n; n = n->next) n->name = buf;
//   (b) a call's result kept in a local   y = pick(x); y->name = buf;
//   (c) either a parameter or a local     y = c ? x : &tmp; y->name = buf;
//   (d) a `void *` parameter (a callback's context), cast in the
//       expression or first given a typed name
//                                         ((struct pr *)ctx)->name = buf;
//                                         struct pr *y = ctx; y->name = buf;
//   (e) holders in an array               struct hp ws[2] = {{x}, {x}}; ws[1].p->name = buf;
// Each leaves a pointer into a dead stack frame in the caller's data.
// The same stores written `x->name = buf`, `pick(x)->name = buf`,
// `(c ? x : &tmp)->name = buf`, `void *v = x; y = v; y->name = buf` and
// (for a table of plain pointers) `t[1]->name = buf` are all errors, so
// the rule exists and each of these is the same store one local variable
// or one loop away. (a) and (d) are the ones real code writes: filling
// in a field of every node, or of a callback's `void *` context, from a
// buffer that turns out to be local.
//
// This is the one place left where "can't name it" is still a silent
// skip rather than a tagged error (docs/core.md, "Fail closed"). A
// fail-closed version: a borrow stored through a pointer that may point
// into caller-visible memory (it holds a parameter's loan) is checked
// against that parameter's lifetime, as the exact case is.
//
// Rust: E0597 (`buf` does not live long enough) for every spelling.
// Matrix: `escape_local__*` x place spelling / reached-through (b14).
// Missing: reached through an inexact alias (a call result in a local, a
// join of a parameter and a local, a loop cursor, a holder element).
// Cause: core/analyze.c store(): the caller-visible check (StoreLocal /
// StoreOutLt) runs on canon(place); when the pointer's alias set isn't a
// single place, canon returns the local's own path (`y->name`), whose
// root is a local, so the store is treated as a store into local memory.
// For (d) the root *is* a parameter, but a `void *` one: its pointee has
// no struct type, so there are no field lifetimes to hold the store to.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

struct lifetimes(a) pr {
  const char *ref(a) name;
};
struct lifetimes(a) pnode {
  const char *ref(a) name;
  struct LT(pnode, a) *own next;
};
struct lifetimes(a, b) hp {
  struct LT(pr, a) *mut(b) p;
};
lifetimes(a, b) static struct LT(pr, a) *mut(b) pick(struct LT(pr, a) *mut(b) x) { return x; }

static void label_all(struct pnode *head, int id) {
  char buf[32];
  snprintf(buf, sizeof buf, "node-%d", id);
  for (struct pnode *n = head; n; n = n->next)
    n->name = buf; // expect-error: storing a reference to local variable 'buf' where the caller can see it
}

static void through_result(struct pr *x, int id) {
  char buf[32];
  snprintf(buf, sizeof buf, "result-%d", id);
  struct pr *y = pick(x);
  y->name = buf; // expect-error: storing a reference to local variable 'buf' where the caller can see it
}

static void either(struct pr *x, int c) {
  char buf[32];
  snprintf(buf, sizeof buf, "either-%d", c);
  struct pr tmp = {""};
  struct pr *y = c ? x : &tmp;
  y->name = buf; // expect-error: storing a reference to local variable 'buf' where the caller can see it
}

static void through_cast(void *ctx, int id) {
  char buf[32];
  snprintf(buf, sizeof buf, "cast-%d", id);
  ((struct pr *)ctx)->name = buf; // expect-error: storing a reference to local variable 'buf' where the caller can see it
}

static void through_ctx(void *ctx, int id) {
  char buf[32];
  snprintf(buf, sizeof buf, "ctx-%d", id);
  struct pr *y = ctx;
  y->name = buf; // expect-error: storing a reference to local variable 'buf' where the caller can see it
}

static void through_holders(struct pr *x, int id) {
  char buf[32];
  snprintf(buf, sizeof buf, "holder-%d", id);
  struct hp ws[2] = {{x}, {x}};
  ws[1].p->name = buf; // expect-error: storing a reference to local variable 'buf' where the caller can see it
}

// for contrast: one expression away, each is caught
static void caught(struct pr *x, int c) {
  char buf[32] = "caught";
  struct pr tmp = {""};
  pick(x)->name = buf;         // expect-error: storing a reference to local variable 'buf' where the caller can see it
  (c ? x : &tmp)->name = buf;  // expect-error: storing a reference to local variable 'buf' where the caller can see it
  void *v = x;
  struct pr *y = v;
  y->name = buf;               // expect-error: storing a reference to local variable 'buf' where the caller can see it
}

static void smash(void) { // reuse the dead frame
  volatile char pad[256];
  memset((char *)pad, 'X', sizeof pad);
}

int main(int argc, char **argv) {
  (void)argv;
  struct pr v = {""};
  struct pnode tail = {"", NULL};
  switch (argc) {
  case 1:
    label_all(&tail, 1);
    v.name = tail.name;
    break;
  case 2: through_result(&v, 2); break;
  case 3: either(&v, 3); break;
  case 4: through_cast(&v, 4); break;
  case 5: through_holders(&v, 5); break;
  case 6: through_ctx(&v, 6); break;
  default: caught(&v, 1); break;
  }
  smash();
  puts(v.name); // stack use after return
  unsafe { free(tail.next); } // (NULL: the one-node list ends here)
  return 0;
}
