// b12 FIXED: every spelling of a function-to-pointer conversion (&f, *f,
// (f), ?: arms, comma, statement expressions, casts) is checked; a value
// lendle can't name is [untracked-fnptr].
//
// (as found:)
// b12 BYPASS (h32, h46): converting a function to a function pointer type
// is checked (ownership, effects, on_ok / on_err, regions must agree), but
// only when the converted expression is a plain function name. The check
// is skipped, or the annotations are lost, for:
//   (a) a conditional: `visit_fn f = c ? sb_touch : sb_destroy;`
//   (b) a function *pointer* converted to another pointer type, which C
//       allows silently because the annotations aren't part of the type:
//       `visit_fn f = ops->destroy;`
//   (c) `*sb_destroy`, `(0, sb_destroy)`, `({ sb_destroy; })`
//   (d) a parameter written with a function type, `void fn(struct sb *own
//       x)`, which C adjusts to a pointer: calls through it don't move
//   (e) `typeof(sb_destroy) *f` and `auto f = sb_destroy`: the pointer's
//       type has no annotations, and nothing is compared
// After any of them a call through the pointer is checked as a plain
// borrow while the function frees its argument.
// (Not counted: a cast through `void (*)(void)` or `void *` and back is
// also silent. Rust needs `transmute` for that, like h23's laundering.)
// Rust: `fn(&mut Sb)` and `fn(Box<Sb>)` are different types; E0308 for
// each of these forms.
// Matrix: no row for function pointers. Missing row: "function pointer
// agrees with the function" x how the function value is written (name,
// `?:`, another pointer, `*f`, comma, statement expression) x how the
// pointer's type is written (declarator, typedef, function-typed
// parameter, typeof, auto).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

struct sb {
  char *own data;
  size_t len;
};
struct sb *own sb_new(const char *s);
void sb_destroy(struct sb *own b); // frees b
void sb_touch(struct sb *b);       // borrows b

typedef void (*visit_fn)(struct sb *b);       // borrows
typedef void (*destroy_fn)(struct sb *own b); // takes
struct ops {
  destroy_fn destroy;
};

// the plain form is caught (h32)
static void plain(struct sb *b) {
  visit_fn f = sb_destroy; // expect-error: 'sb_destroy' doesn't match the function pointer type
  f(b);
}

// (a) a conditional
static void conditional(int c) {
  visit_fn f = c ? sb_touch : sb_destroy; // expect-error: 'sb_destroy' doesn't match the function pointer type
  struct sb *own b = sb_new("a");
  if (!b)
    return;
  f(b);          // frees b when c is 0
  sb_destroy(b); // double free
}

// (b) pointer to pointer
static void pointer_to_pointer(const struct ops *o) {
  visit_fn f = o->destroy; // expect-error: doesn't match the function pointer type
  struct sb *own b = sb_new("b");
  if (!b)
    return;
  f(b);          // frees b
  sb_destroy(b); // double free
}

// (c) other spellings of the function
static void spelled(int which) {
  visit_fn f = *sb_destroy; // expect-error: 'sb_destroy' doesn't match the function pointer type
  if (which)
    f = ({ sb_destroy; }); // expect-error: 'sb_destroy' doesn't match the function pointer type
  struct sb *own b = sb_new("c");
  if (!b)
    return;
  f(b);
  sb_destroy(b); // double free
}

// (d) a function-typed parameter: the call must move b
static void apply(struct sb *own b, void fn(struct sb *own x)) {
  fn(b);
  sb_destroy(b); // double free // expect-error: use of moved value 'b'
}

// (e) typeof and auto
static void deduced(int which) {
  struct sb *own b = sb_new("e");
  if (!b)
    return;
  if (which) {
    typeof(sb_destroy) *f = sb_destroy;
    f(b);
  } else {
    auto g = sb_destroy;
    g(b);
  }
  sb_destroy(b); // double free // expect-error: use of moved value 'b'
}

int main(int argc, char **argv) {
  (void)argv;
  struct ops o = {sb_destroy};
  struct sb *own b = sb_new("main");
  if (!b)
    return 1;
  switch (argc) {
  case 1: conditional(0); break;
  case 2: pointer_to_pointer(&o); break;
  case 3: spelled(0); break;
  case 4: spelled(1); break;
  case 5: apply(sb_new("d"), sb_destroy); break;
  case 6: deduced(0); break;
  case 7: deduced(1); break;
  default: plain(b); break; // b is freed through f, and again below
  }
  sb_destroy(b);
  return 0;
}

struct sb *own sb_new(const char *s) {
  struct sb *own b = malloc(sizeof *b);
  if (!b)
    return NULL;
  b->data = strdup(s);
  b->len = strlen(s);
  return b;
}
void sb_destroy(struct sb *own b) {
  if (!b)
    return;
  free(b->data);
  free(b);
}
void sb_touch(struct sb *b) { b->len = 0; }
