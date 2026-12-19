// Owned fields of a struct handled by value are not moved when the struct
// is copied, passed or returned, and results are never leak-checked.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

struct str {
  char *own p;
  size_t n;
};

struct str str_new(const char *s) {
  return (struct str){strdup(s), strlen(s)};
}
void str_drop(struct str s) { free(s.p); }

// (a) copy: two owners of one buffer
void copy_double_free(void) {
  struct str a = str_new("x");
  struct str b = a;
  free(a.p); // expect-error: use of moved value 'a.p'
  free(b.p); // double free
}

// (b) pass by value to a function that frees it, then use and free again
void pass_then_use(void) {
  struct str a = {strdup("x"), 1};
  str_drop(a);
  puts(a.p);  // use after free // expect-error: use of moved value 'a.p'
  free(a.p);  // double free // expect-error: use of moved value 'a.p'
}

// (c) a struct returned by value is never required to be freed
void leak_result(void) {
  struct str a = str_new("x");
  printf("%zu\n", a.n);
} // a.p leaks // expect-error: 'a.p' leaks

// (d) overwrite a live struct value: the old buffer leaks
void overwrite_leak(void) {
  struct str a = {strdup("x"), 1};
  a = str_new("y"); // "x" leaks // expect-error: assigning to 'a.p' leaks the owned pointer it held
  free(a.p);
}

// (e) copy out through a pointer: owner and copy both free
void copy_from_borrow(struct str *s) {
  struct str mine = *s;
  free(mine.p);
} // caller's s->p dangles // expect-error: 's->p' is moved out of a borrowed struct and not replaced before returning
