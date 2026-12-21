// h74 FIXED: a call forgets every field or element alias entry it can
// reach and write: entries behind a pointer, or in a variable whose
// address is taken anywhere in the function, whose holder struct (or a
// pointer slot to their target type) the arguments' types reach; a void *
// argument reaches everything. The drop through w.h is then an untracked
// take again (the duty error), and v.s leaks.
//
// h74 HOLE (silent; bug in the new alias logic): a pointer kept in a
// field stays "known" across a call that can reach the holder by any
// route other than the holder itself being the argument.
//
// After `struct hold w = {&v};` lendle knows w.h is &v, and a drop or
// free through w.h is booked on v. A callee given `&w` (or `&w.h`)
// forgets that, as docs/core.md says. A callee that reaches w through
// another pointer does not:
//   (a) a context struct with a pointer to the holder   poke(&cx, &u)
//   (b) a pointer to a pointer to the holder             poke_pp(&pw, &u)
//   (c) an array of holder pointers                      poke_arr(arr, &u)
//   (d) a `void *` context                               poke_void(&cx, &u)
//   (e) a context holding the slot's address             poke_slot(&sx, &u)
// Each callee below is ordinary checked code that lendle accepts, and
// each re-points w.h from v to u. The caller then drops "v" through
// w.h (really u) and frees u.s again: a double free, and v.s leaks.
// lendle reports nothing. Before the alias round (df266f5) the drop left
// an obligation on w.h ("moved out of a borrowed struct"), so every one
// of these was an error; the exact entry made them silent.
//
// Rust: the drop through the borrow is the error (E0507: cannot move out
// of `*w.h` which is behind a mutable reference). The re-pointing itself
// is safe Rust (`c.w.h = x` with `x: &'a mut H`), which is why the
// caller may not assume where w.h points after the call.
// Matrix: `held_*` has "through an alias of the holder" and "callee
// given the holder". Missing: callee given something that *reaches* the
// holder (struct field, `**`, table, void *, slot address).
// Cause: core/analyze.c, lend_mut / alias_forget_at are applied to the
// argument's own place (and below it), not to what the argument's
// pointers lead to. An argument that holds a mutable pointer to a place
// with alias entries has to forget those entries too (or every entry of
// that shape, as a store through an unnamed pointer does).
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
struct lifetimes(a, b) ctx {
  struct LT(hold, a) *mut(b) w;
  int calls;
};
struct lifetimes(a, b) slotctx {
  struct h *mut(a) *mut(b) slot;
  int calls;
};

static void h_drop(struct h *drop p) { free(p->s); }

// the callees: each points the holder at another struct of the same
// lifetime (Rust: `c.w.h = x`)
lifetimes(a, b) static void poke(struct LT(ctx, a, b) *c, struct h *mut(a) x) {
  c->w->h = x;
  c->calls++;
}
lifetimes(a, b, c) static void poke_pp(struct LT(hold, a) *mut(b) *mut(c) pp, struct h *mut(a) x) {
  (*pp)->h = x;
}
lifetimes(a, b) static void poke_arr(struct LT(hold, a) *mut(b) *arr, struct h *mut(a) x) {
  arr[0]->h = x;
}
lifetimes(a) static void poke_void(void *p, struct h *mut(a) x) {
  struct LT(ctx, a, _) *c = p;
  poke(c, x);
}
lifetimes(a, b) static void poke_slot(struct LT(slotctx, a, b) *c, struct h *mut(a) x) {
  *c->slot = x;
  c->calls++;
}

static void via_ctx(void) {
  struct h v, u;
  v.s = strdup("v");
  u.s = strdup("u");
  struct hold w = {&v};
  struct ctx cx = {&w, 0};
  poke(&cx, &u); // w.h is &u now
  h_drop(w.h);  // frees u.s; lendle books it on v
  free(u.s);    // double free
} // expect-error: 'v.s' leaks // expect-error: is moved out of a borrowed struct and not replaced

static void via_pp(void) {
  struct h v, u;
  v.s = strdup("v");
  u.s = strdup("u");
  struct hold w = {&v};
  struct hold *pw = &w;
  poke_pp(&pw, &u);
  h_drop(w.h);
  free(u.s);
} // expect-error: 'v.s' leaks // expect-error: is moved out of a borrowed struct and not replaced

static void via_table(void) {
  struct h v, u;
  v.s = strdup("v");
  u.s = strdup("u");
  struct hold w = {&v};
  struct hold *arr[1] = {&w};
  poke_arr(arr, &u);
  h_drop(w.h);
  free(u.s);
} // expect-error: 'v.s' leaks // expect-error: is moved out of a borrowed struct and not replaced

static void via_void(void) {
  struct h v, u;
  v.s = strdup("v");
  u.s = strdup("u");
  struct hold w = {&v};
  struct ctx cx = {&w, 0};
  poke_void(&cx, &u);
  h_drop(w.h);
  free(u.s);
} // expect-error: 'v.s' leaks // expect-error: is moved out of a borrowed struct and not replaced

static void via_slot(void) {
  struct h v, u;
  v.s = strdup("v");
  u.s = strdup("u");
  struct hold w = {&v};
  struct slotctx sx = {&w.h, 0};
  poke_slot(&sx, &u);
  h_drop(w.h);
  free(u.s);
} // expect-error: 'v.s' leaks // expect-error: is moved out of a borrowed struct and not replaced

// the documented case, for contrast: the holder itself is the argument
lifetimes(a) static void set(struct LT(hold, a) *w, struct h *mut(a) x) { w->h = x; }
static void direct(void) {
  struct h v, u;
  v.s = strdup("v");
  u.s = strdup("u");
  struct hold w = {&v};
  set(&w, &u);
  h_drop(w.h);
  free(u.s);
  free(v.s);
} // expect-error: 'w.h->s' is moved out of a borrowed struct and not replaced

int main(int argc, char **argv) {
  (void)argv;
  switch (argc) {
  case 1: via_ctx(); break;
  case 2: via_pp(); break;
  case 3: via_table(); break;
  case 4: via_void(); break;
  case 5: via_slot(); break;
  default: direct(); break;
  }
  return 0;
}
