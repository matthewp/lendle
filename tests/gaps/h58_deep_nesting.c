// h58 HOLE: owned fields nested nine or more structs deep (by value) are
// invisible to the walks that enumerate a struct's owned fields. At depth
// 9 an init function needn't set the field, a destructor needn't free it,
// a local filled by an init call isn't a leak, and freeing the heap struct
// doesn't mention it. (At depth 8 all of these are reported.) A direct use
// of the place is still tracked, which gives the false positive at the
// end: after the init call the field still counts as uninitialized.
// Rust has no depth limit: drop glue and initialisation are structural.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

struct l0 { char *own name; };
struct l1 { struct l0 a; };
struct l2 { struct l1 a; };
struct l3 { struct l2 a; };
struct l4 { struct l3 a; };
struct l5 { struct l4 a; };
struct l6 { struct l5 a; };
struct l7 { struct l6 a; };
struct l8 { struct l7 a; };
struct l9 { struct l8 a; };

void deep_init(struct l9 *uninit p) { p->a.a.a.a.a.a.a.a.a.name = strdup("x"); }
void deep_drop(struct l9 *drop p) { free(p->a.a.a.a.a.a.a.a.a.name); }
void deep_init_bad(struct l9 *uninit p) { (void)p; } // known-gap: is not initialized before returning, but 'p' is an uninit parameter
void deep_drop_bad(struct l9 *drop p) { (void)p; } // known-gap: still holds an owned pointer when the function returns, but 'p' is a drop parameter

void leak_local(void) {
  struct l9 x;
  deep_init(&x);
} // known-gap: leaks

void leak_heap(void) {
  struct l9 *own h = malloc(sizeof *h);
  if (!h)
    return;
  deep_init(h);
  free(h); // known-gap: freeing 'h' leaks
}

void garbage(void) {
  struct l9 x;
  deep_init_bad(&x);
  deep_drop(&x); // frees an uninitialized pointer
}

void correct(void) {
  struct l9 x;
  deep_init(&x);
  free(x.a.a.a.a.a.a.a.a.a.name); // known-fp: use of uninitialized owned pointer
}

int main(int argc, char **argv) {
  (void)argv;
  if (argc == 1) {
    leak_local();
  } else if (argc == 2) {
    leak_heap();
  } else if (argc == 3) {
    garbage();
  } else if (argc == 4) {
    struct l9 x;
    deep_init(&x);
    deep_drop_bad(&x); // leaks: "dropped"
  } else {
    correct();
  }
  return 0;
}
