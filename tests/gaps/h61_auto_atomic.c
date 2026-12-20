// h61 FIXED: auto, __auto_type, typeof and _Atomic types are read through,
// so a deduced owner is an owner; a pointer type lendle can't read is
// [untracked-type].
//
// (as found:)
// h61 HOLE: a local whose type is deduced or atomic isn't tracked at all.
// C23 `auto p = ...`, GNU `__auto_type` (what type-generic macros expand
// to), `typeof(char *) p` (a type operand; `typeof(expr)` is fine) and
// `_Atomic(T *)` / `T *_Atomic` pointers get no ownership state and
// carry no loans: a use after free, a double free, a leak and a dangling
// borrow through one are all accepted. Lendle parses every file as C23, so
// `auto` is ordinary code. (A struct copied into an `auto` variable is
// still a move, (e): it is the pointer cases that are lost. An `auto`
// function pointer loses its annotations too, see b12.)
// Rust: `let q = p;` moves or borrows exactly like a declared type; there
// is no way to opt out of tracking by not writing the type. AtomicPtr holds
// raw pointers, and freeing through one needs unsafe.
// Matrix: every cell declares its places with a written type. Missing
// column: how the place's type is spelled (auto, __auto_type, _Atomic,
// typeof, a typedef).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

struct str {
  char *own p;
  size_t n;
};

// (a) the owner is an `auto` variable
static void auto_owner(void) {
  auto p = strdup("auto");
  if (!p)
    return;
  free(p);
  puts(p); // use after free // expect-error: after it was freed
  free(p); // double free // expect-error: double free
}

// (b) an `auto` borrow of an owner outlives it
static void auto_borrow(void) {
  char *own p = strdup("borrowed");
  if (!p)
    return;
  auto view = p;
  free(p); // expect-error: use of moved value 'p'
  puts(view); // use after free
} // expect-error: 'view' leaks: owned pointer is not freed or moved before the end of its scope

// (c) nothing is owed for it either
static void auto_leak(void) {
  auto p = strdup("leaked");
  (void)p;
} // expect-error: leaks

// (d) what a type-generic macro does
static void generic_macro(struct str *s) {
  __auto_type old = s->p;
  free(s->p); // expect-error: use of moved value 's->p'
  s->p = strdup("new");
  puts(old); // use after free (old took it from s->p: caught at the free above)
} // expect-error: 'old' leaks: owned pointer is not freed or moved before the end of its scope

// (e) a struct with an owned field, copied into an `auto` variable: caught
static void auto_struct(void) {
  struct str a = {strdup("copied"), 6};
  auto b = a; // moves a.p
  free(b.p);
  free(a.p); // double free // expect-error: use of moved value 'a.p'
}

// (f) an atomic pointer
static void atomic_owner(void) {
  _Atomic(char *) p = strdup("atomic");
  free(p);
  free(p); // double free // expect-error: double free
}

// (h) typeof with a type operand
static void typeof_type(void) {
  typeof(char *) p = strdup("typeof");
  free(p);
  free(p); // double free // expect-error: double free
}

// (g) a pointer to a local escapes through `auto`
static const char *ref(static) auto_escape(void) {
  char buf[16] = "on the stack";
  auto q = buf;
  return q; // expect-error: returning a reference to local variable 'buf'
}

int main(int argc, char **argv) {
  (void)argv;
  struct str s = {strdup("old"), 3};
  switch (argc) {
  case 1: auto_owner(); break;
  case 2: auto_borrow(); break;
  case 3: auto_leak(); break;
  case 4: generic_macro(&s); break;
  case 5: auto_struct(); break;
  case 6: atomic_owner(); break;
  case 7: typeof_type(); break;
  default: puts(auto_escape()); break;
  }
  free(s.p);
  return 0;
}
