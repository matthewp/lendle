// b15 FIXED (fail closed): a conversion between function pointer types of
// different shape (parameter count, variadic, a pointer slot or result on
// one side only) is [untracked-fnptr]: the function behind the value can't
// be told. A named function converted to a type of another shape is an
// error when either side has annotations (free_it to generic_fn here);
// unannotated ones (keep_it) pass, since nothing is relied on until the
// conversion back.
//
// b15 BYPASS (silent; of b12 / [untracked-fnptr]): a function pointer
// that goes through the "generic" function pointer type on its way to an
// annotated one is never compared with anything.
//
// Round 4 made every conversion of a *function* to a function pointer
// type compare contracts (b12), and a `void *` (dlsym) made into an
// annotated function pointer type [untracked-fnptr]. C's other generic
// carrier is a function pointer type that says nothing:
//     typedef void (*generic_fn)(void);          // GLib's GCallback
//     generic_fn g = (generic_fn)keep_it;        // accepted: nothing to compare
//     dtor_t d = (dtor_t)g;                      // accepted: g is "a function pointer"
// The first cast has no annotations on the target to check against, and
// the second compares two *types* whose parameter lists don't line up,
// so neither the function's contract nor [untracked-fnptr] applies.
//   (a) a function that only borrows its argument, called as a
//       destructor: the caller's string is "moved" and never freed;
//   (b) a destructor called as a plain borrower: freed in the callee,
//       freed again by the caller;
//   (c) the same through a registry (a struct field of the generic
//       type), which is how callback tables are written.
// Going through `void (*)(char *)` instead is caught (parameter 1
// differs), and so is `void *`.
//
// Rust: fn pointers of different types don't convert; `transmute` is
// unsafe. The safe twin is E0308 (mismatched types).
// Matrix: `fnptr_conv__*` crosses the conversion *spellings* (init,
// assignment, cast, argument, return, field, table, ?:) with one hop.
// Missing: two hops through a carrier type (`void (*)(void)`, a
// different-arity type, `uintptr_t` is h23), on both directions.
// Cause: core/check.c check_fnconv() (line 737) compares parameter
// slots pairwise up to the shorter list (`i < f->np && i < t->np`) and
// skips a slot unless both sides are pointers. `void (*)(void)` has no
// slots, so both hops compare nothing and no tag is raised. A conversion
// between function pointer types of different shape should be
// [untracked-fnptr] (the function behind the value can't be told), and
// a named function converted to a type of another shape an error.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

typedef void (*generic_fn)(void);
typedef void (*dtor_t)(char *own);
typedef void (*visit_t)(char *);

struct registry {
  generic_fn on_item; // "cast it back before calling"
};

static void keep_it(char *s) { s[0] = '#'; }
static void free_it(char *own s) { free(s); }

// (a) a borrower called as a destructor
static void leak_through(void) {
  generic_fn g = (generic_fn)keep_it;
  dtor_t d = (dtor_t)g; // expect-error: [untracked-fnptr]
  char *own p = strdup("never freed");
  d(p); // p counts as moved
}

// (b) a destructor called as a borrower
static void double_free_through(void) {
  generic_fn g = (generic_fn)free_it; // expect-error: 'free_it' doesn't match the function pointer type it is converted to: it takes 1 parameter but the pointer type takes 0
  visit_t v = (visit_t)g; // expect-error: [untracked-fnptr]
  char *own p = strdup("freed twice");
  v(p);
  free(p); // double free
}

// (c) through a registry
static void registry_call(struct registry *r) {
  char *own p = strdup("freed twice");
  ((visit_t)r->on_item)(p); // expect-error: [untracked-fnptr]
  free(p);
}

// for contrast: one hop, or a carrier with the same shape, is caught
static void caught(void) {
  dtor_t d = (dtor_t)keep_it; // expect-error: 'keep_it' doesn't match the function pointer type it is converted to
  visit_t v = keep_it;
  dtor_t d2 = (dtor_t)v; // expect-error: doesn't match the function pointer type it is converted to
  (void)d;
  (void)d2;
}

int main(int argc, char **argv) {
  (void)argv;
  struct registry r = {(generic_fn)free_it}; // expect-error: it takes 1 parameter but the pointer type takes 0
  switch (argc) {
  case 1: leak_through(); break;
  case 2: double_free_through(); break;
  case 3: registry_call(&r); break;
  default: caught(); break;
  }
  return 0;
}
