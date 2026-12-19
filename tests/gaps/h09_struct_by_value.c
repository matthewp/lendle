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
  free(a.p); // known-gap: use of moved value 'a.p'
  free(b.p); // double free
}

// (b) pass by value to a function that frees it, then use and free again
void pass_then_use(void) {
  struct str a = {strdup("x"), 1};
  str_drop(a);
  puts(a.p);  // use after free // known-gap: use of moved value 'a.p'
  free(a.p);  // double free // known-gap: use of moved value 'a.p'
}

// (c) a struct returned by value is never required to be freed
void leak_result(void) {
  struct str a = str_new("x");
  printf("%zu\n", a.n);
} // a.p leaks // known-gap: 'a.p' leaks

// (d) overwrite a live struct value: the old buffer leaks
void overwrite_leak(void) {
  struct str a = {strdup("x"), 1};
  a = str_new("y"); // "x" leaks // known-gap: assigning to 'a.p' leaks the owned pointer it held
  free(a.p);
}

// (e) copy out through a pointer: owner and copy both free
void copy_from_borrow(struct str *s) {
  struct str mine = *s;
  free(mine.p);
} // caller's s->p dangles // known-gap: 's->p' is moved out of a borrowed struct and not replaced before returning
