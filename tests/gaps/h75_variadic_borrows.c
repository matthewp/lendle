// h75 FIXED (fail closed): a pointer read with va_arg is a borrow for the
// call only, under a lifetime the function can't name (it can't be kept
// in a 'static place, returned or stored where the caller can see it); a
// struct read with va_arg owns its owned fields. In the caller, a pointer
// to non-const data in the `...` of a checked variadic function is lent
// mutably, and a by-value struct with owners there is [untracked-effect]
// like an owner (h67). (b) is refused in the callee, at the store.
//
// h75 HOLE (silent; a missing dimension: borrows through `...`; the
// borrow-side twin of h67): a pointer passed in the variadic part of a
// call is lent *shared* for the call (h20: only scanf-style functions
// write), but the callee's `va_arg(ap, T *)` is an ordinary unannotated
// pointer with no lifetime: checked code may write through it, re-point
// what it reaches, and keep it.
//
// h67 closed the ownership side (an owner in `...` is
// [untracked-effect]; `va_arg` into an owner is [untracked-place]).
// The borrow side has no rule on either end:
//   (a) the callee grows a buffer it got through `...` while the caller
//       holds a view of the old one: use after free;
//   (b) the callee stores the pointer in a `ref(static)` global: the
//       caller passed a stack buffer;
//   (c) the callee re-points a holder (`w->h = x`): the caller's alias
//       entry for w.h is stale (as h74);
//   (d) a struct with an owned field passed by value in `...` is taken
//       as moved by the caller, and the callee's copy may be dropped on
//       the floor: a leak neither side reports.
// Every function below is checked code with no diagnostics. This is the
// shape of `curl_easy_setopt(h, CURLOPT_WRITEDATA, &local)`, of
// `g_object_set`, of every `set_options(obj, KEY, ptr, ..., NULL)`.
//
// Rust: no safe variadics. The closest safe model passes a slice of
// references, and each use is refused: (a) E0502, (b) E0521 / E0597,
// (d) needs no twin (a moved value is dropped).
// Matrix: `variadic_owner` is the only variadic row. Missing: `...` as an
// argument position for borrow_conflict, escape_local, held_* and
// by-value structs; `va_arg` as a value source on the store rows.
// Cause: core/analyze.c call(): arguments past the last named parameter
// get a shared borrow for the call only (mutable for scanf-style), and
// no alias_forget_at; on the callee side a `va_arg` value is V_... with
// no loans and no parameter placeholder, so StoreStatic / StoreOutLt /
// the caller-visible store checks have nothing to compare. Fail closed
// would make `va_arg` of a pointer a borrow for the call only (not
// writable unless the pointee type is non-const AND the caller lent it
// mutably; never storable), or require `unsafe` around it.
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

// (not a bounds test: its indexing and pointer arithmetic go unchecked)
#pragma lendle no_bounds

struct sb {
  char *own data;
  size_t len;
};
struct h {
  char *own s;
};
struct lifetimes(a) hold {
  struct h *mut(a) h;
};
enum opt { OPT_END, OPT_APPEND, OPT_NAME, OPT_TARGET, OPT_ITEM };

static const char *ref(static) kept_name = "";

static const char *sb_view(const struct sb *b) { return b->data; }
static void h_drop(struct h *drop p) { free(p->s); }

// set_opts(OPT_APPEND, &sb, "text", OPT_NAME, name, OPT_END)
static void set_opts(int first, ...) {
  va_list ap;
  va_start(ap, first);
  for (int o = first; o != OPT_END; o = va_arg(ap, int)) {
    if (o == OPT_APPEND) { // (a) writes through the pointer
      struct sb *b = va_arg(ap, struct sb *);
      const char *s = va_arg(ap, const char *);
      size_t n = strlen(s);
      char *own t = malloc(b->len + n + 1);
      if (!t)
        exit(1);
      memcpy(t, b->data, b->len);
      memcpy(t + b->len, s, n + 1);
      free(b->data);
      b->data = t;
      b->len += n;
    } else if (o == OPT_NAME) { // (b) keeps the pointer
      kept_name = va_arg(ap, const char *); // expect-error: a 'static' borrow is needed here, but this one has lifetime '_'
    } else if (o == OPT_TARGET) { // (c) re-points a holder
      struct hold *w = va_arg(ap, struct hold *);
      struct h *x = va_arg(ap, struct h *);
      w->h = x;
    } else if (o == OPT_ITEM) { // (d) a struct by value, never freed
      struct h it = va_arg(ap, struct h);
      (void)it;
    } // expect-error: leaks
  }
  va_end(ap);
}

static void grow_under_view(void) {
  struct sb b = {strdup("hello"), 5};
  const char *view = sb_view(&b);
  set_opts(OPT_APPEND, &b, ", world, and more than the old block held", OPT_END); // expect-error: cannot borrow 'b' as mutable because it is also borrowed as shared
  puts(view); // use after free
  free(b.data);
}

static void keep_local(void) {
  char name[32];
  snprintf(name, sizeof name, "local-%d", 42);
  set_opts(OPT_NAME, name, OPT_END); // (refused in the callee, where va_arg's borrow is kept)
}

static void repoint(void) {
  struct h v, u;
  v.s = strdup("v");
  u.s = strdup("u");
  struct hold w = {&v};
  set_opts(OPT_TARGET, &w, &u, OPT_END);
  h_drop(w.h); // drops u; lendle books it on v
  free(u.s);   // double free
} // expect-error: 'v.s' leaks // expect-error: is moved out of a borrowed struct and not replaced

static void item_by_value(void) {
  struct h it = {strdup("item")};
  set_opts(OPT_ITEM, it, OPT_END); // `it` counts as moved; nobody frees it.s // expect-error: can't tell whether 'set_opts' takes the owner
}

static void smash(void) { // reuse the dead frame
  volatile char pad[256];
  memset((char *)pad, 'X', sizeof pad);
}

int main(int argc, char **argv) {
  (void)argv;
  switch (argc) {
  case 1: grow_under_view(); break;
  case 2:
    keep_local();
    smash();
    puts(kept_name); // stack use after return
    break;
  case 3: repoint(); break;
  default: item_by_value(); break;
  }
  return 0;
}
