// Copies of a mutable borrow: struct copy, array initializer, and a load
// through a pointer to the pointer all give two usable mut pointers.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

struct lifetimes(a) cursor {
  char *mut(a) p;
};

// (a) copying a struct that holds a mut borrow
void struct_copy(void) {
  char c = 'a';
  struct LT(cursor, _) a = {&c};
  struct LT(cursor, _) b = a;
  *a.p = 'x'; // known-gap: use of moved value 'a.p'
  *b.p = 'y';
  *a.p = 'z';
}

// (b) two mut borrows of x in one array initializer
int array_init(void) {
  int x = 0;
  int *arr[2] = {&x, &x}; // known-gap: cannot borrow 'x' as mutable more than once at a time
  *arr[0] = 1;
  *arr[1] = 2;
  return x;
}

// (c) a second mut pointer loaded through a pointer to the first
int through_pp(void) {
  int x = 0;
  int *a = &x;
  int **pa = &a;
  int *b = *pa;
  *a = 1; // known-gap: cannot assign to '*a' because it is borrowed
  *b = 2;
  *a = 3;
  return x;
}
