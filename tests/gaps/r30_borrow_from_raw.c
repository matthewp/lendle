// r30 (third trial): a borrow made from a raw pointer,
// `unsafe struct node *mut(_) n = r;`, is checked from there on like a
// borrowed parameter. Its owned fields are its own places: moving one out
// and not putting it back, freeing it twice, or overwriting it is an error.
// (It was first taken for another name of the raw target, whose fields
// aren't tracked, so these were missed or misreported.)
#include <stdlib.h>
#include "lendle.h"

struct node { struct node *raw prev; struct node *own next; unsigned char *own entry; };

void refill(struct node *raw r) {
  unsafe struct node *mut(_) n = r;
  unsigned char *own x = malloc(4);
  free(n->entry);
  n->entry = x;
}

void free_twice(struct node *raw r) {
  unsafe struct node *mut(_) n = r;
  free(n->entry);
  free(n->entry); // expect-error: double free of 'n->entry'
} // expect-error: 'n->entry' is moved out of a borrowed struct and not replaced

void not_replaced(struct node *raw r) {
  unsafe struct node *mut(_) n = r;
  free(n->entry);
} // expect-error: 'n->entry' is moved out of a borrowed struct and not replaced

void overwrite(struct node *raw r) {
  unsafe struct node *mut(_) n = r;
  n->entry = malloc(3); // expect-error: assigning to 'n->entry' leaks the owned pointer it held
}

// a borrow made from raw holds no loan: the raw pointer may still be used
int both(struct node *raw r) {
  unsafe const struct node *ref(_) a = r;
  unsafe const struct node *ref(_) b = r;
  return a->entry[0] + b->entry[0];
}
