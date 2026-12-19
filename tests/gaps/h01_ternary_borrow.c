// A borrow made through ?: is not recorded for either arm.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

// (a) the classic "value or default" pick, then the value is freed
void pick_then_free(int use_heap) {
  char *heap = strdup("heap");
  if (!heap)
    return;
  const char *name = use_heap ? heap : "default";
  free(heap); // expect-error: cannot free 'heap' because it is borrowed
  puts(name); // use after free when use_heap
}

// (b) two owners, borrow one of them
void pick_owner(int c) {
  char *p = strdup("p");
  char *q = strdup("q");
  if (!p || !q) {
    free(p);
    free(q);
    return;
  }
  char *cur = c ? p : q;
  free(p); // expect-error: cannot free 'p' because it is borrowed
  free(q); // expect-error: cannot free 'q' because it is borrowed
  cur[0] = 'x'; // use after free
}

// (c) addresses of two locals: only the first arm is borrowed
int pick_local(int c) {
  int x = 1, y = 2;
  const int *r = c ? &x : &y;
  y = 5; // y is borrowed by r // expect-error: cannot assign to 'y' because it is borrowed
  return *r;
}

// (d) dangling: the second arm is a local in an inner scope
int pick_dangling(int c) {
  int x = 1;
  const int *r = &x;
  {
    int y = 2;
    r = c ? &x : &y;
  } // expect-error: 'y' does not live long enough
  return *r; // y is gone
}

// (e) returned: the local array is the second arm
const char *name_or_default(const char *dflt, int use_dflt) {
  char local[16] = "local";
  return use_dflt ? dflt : local; // dangling when !use_dflt // expect-error: returning a reference to local variable 'local'
}
