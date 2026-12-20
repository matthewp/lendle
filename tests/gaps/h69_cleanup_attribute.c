// h69 HOLE (and false positive): `__attribute__((cleanup(fn)))`, the
// scope-exit destructor of GNU C (systemd's `_cleanup_free_`, GLib's
// `g_autofree` / `g_autoptr`, the kernel's `__free()`): the compiler calls
// `fn(&var)` when the variable goes out of scope. The checker doesn't
// know the attribute, so
//   * correct code is rejected: an owner with a cleanup "leaks" at its `}`;
//   * wrong code is accepted: freeing it by hand as well (a double free at
//     the `}`), or returning it without the take that disarms the cleanup
//     (the caller gets a freed pointer as an owner).
// (A borrow stored in the caller's struct is caught, as for any local
// owner.)
// This is the one place C has Rust's `Drop`, and what it needs is the
// model Rust has: the scope end is a call of the destructor on the place
// (an error if it is freed already; satisfied if it is NULL or moved-and-
// nulled), and no leak is owed.
// Rust: the twin of the correct functions is just `let p = String::...;`.
// A value dropped by hand is moved, so there is no second drop, and a
// returned value is moved out, so it isn't dropped: neither bug can be
// written. The nearest thing is calling the destructor in place and
// letting the scope drop it again, which needs `unsafe`
// (ptr::drop_in_place); keeping a borrow past the scope is E0597.
// Matrix: no row for scope exit beyond `leak_at_end`. Missing: "owner with
// a cleanup" as a place kind (local with cleanup(fn), for the ownership
// rows and the escape rows).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

// FIXED: the cleanup runs as freep(&p) at the end of p's scope, checked
// like any call. Its contract says what it does to p: `clear` (freed and
// NULL), as here. With a plain `char *own *p` (may replace it) p would
// still own its memory afterwards, and leak.
static inline void freep(char *own *clear p) {
  free(*p);
  *p = NULL;
}
#define _cleanup_free_ __attribute__((cleanup(freep)))

struct lifetimes(a) view {
  const char *ref(a) p;
};

// correct: freed by the cleanup
static size_t correct(const char *s) {
  _cleanup_free_ char *own p = strdup(s);
  return p ? strlen(p) : 0;
}

// (a) freed by hand, and again by the cleanup
static void freed_twice(const char *s) {
  _cleanup_free_ char *own p = strdup(s);
  if (p)
    puts(p);
  free(p);
} // double free here // expect-error: use of 'p' after it was freed

// (b) a borrow that outlives the scope: caught
static void borrow_escapes(struct view *v, const char *s) {
  _cleanup_free_ char *own p = strdup(s);
  v->p = p; // expect-error: storing a reference to data owned by 'p' where the caller can see it
}

// (c) moved out without disarming the cleanup
static char *own moved_out(const char *s) {
  _cleanup_free_ char *own p = strdup(s);
  return p; // freed on the way out: the caller gets a dangling owner // expect-error: use of moved value
}

int main(int argc, char **argv) {
  (void)argv;
  struct view v = {""};
  char *own r = NULL;
  switch (argc) {
  case 1: freed_twice("a"); break;
  case 2:
    borrow_escapes(&v, "b");
    puts(v.p); // use after free
    break;
  case 3:
    r = moved_out("c");
    if (r)
      puts(r); // use after free
    break;
  default: printf("%zu\n", correct("correct")); break;
  }
  free(r); // after moved_out: double free
  return 0;
}
