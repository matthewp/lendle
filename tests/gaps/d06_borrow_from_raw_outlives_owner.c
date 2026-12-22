// d06 STILL BY DESIGN, as Rust: a borrow made from a raw pointer holds no
// loan.
//
// d06 BY DESIGN (docs/core.md: "Such a borrow holds no loan (it may live
// as long as the code says, as `&mut *p` in Rust)"): a borrow made from a
// raw pointer does not constrain the owner the raw pointer came from.
// The owner may be freed while the borrow is live, and the borrow is
// then used in checked code.
//
//   (a) raw copy of an owner, unsafe borrow, free through the owner, use
//       of the borrow;
//   (b) two mutable borrows of one node made from the same raw pointer;
//   (c) for contrast: the same borrow made from the owner (in unsafe code
//       too) holds its loan.
// This is Rust's rule: `unsafe { &mut *p }` has a lifetime the code
// picks, and the twin compiles (Miri reports it at run time). It is
// here so the limit is on record with a test: after `unsafe T *mut(_) n
// = r;`, "checked from there on" covers n's own fields (r30), and
// nothing about how long the node lives.
#include <stdio.h>
#include <stdlib.h>
#include "lendle.h"

struct node {
  struct node *raw prev;
  int *own data;
  int value;
};

static struct node *own node_new(int v) {
  struct node *own n = malloc(sizeof *n);
  if (!n)
    exit(1);
  n->prev = NULL;
  n->data = NULL;
  n->value = v;
  return n;
}
static void node_free(struct node *own n) {
  free(n->data);
  free(n);
}

// (a)
static int outlives(void) {
  struct node *own o = node_new(7);
  struct node *raw r = o;
  unsafe const struct node *ref(_) b = r;
  node_free(o);
  return b->value; // use after free: accepted by design
}

// (b)
static int two_writers(struct node *raw r) {
  unsafe struct node *mut(_) a = r;
  unsafe struct node *mut(_) b = r;
  a->value = 1;
  b->value = 2;
  return a->value;
}

// (c) made from the owner: checked
static int from_owner(void) {
  struct node *own o = node_new(7);
  unsafe const struct node *ref(_) b = o;
  node_free(o); // expect-error: cannot move out of 'o' because it is borrowed
  return b->value;
}

int main(int argc, char **argv) {
  (void)argv;
  int r;
  if (argc == 1)
    r = outlives();
  else if (argc == 2) {
    struct node *own o = node_new(1);
    r = two_writers(o);
    node_free(o);
  } else
    r = from_owner();
  printf("%d\n", r);
  return 0;
}
