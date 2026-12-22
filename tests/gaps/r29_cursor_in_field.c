// r29 (third trial): a cursor into a buffer that a struct field
// owns, `node->entry = bk_delete(node->entry, *p, p)`. A tie names a
// parameter (`ref(bk)`), not a field path like node->entry, so a cursor
// kept apart from its buffer (in an iterator, or passed by pointer next to
// the node) is raw, and each use is one unsafe statement. A cursor kept
// in a local next to the buffer it points into is checked, as in r24.
#include <stdlib.h>
#include "lendle.h"

unsigned char *own bk_delete(unsigned char *own bk, unsigned char *ref(bk) p,
                             unsigned char *ref(return) *uninit newp);
lifetimes(a) unsigned char *ref(a) bk_first(unsigned char *ref(a) bk);

struct node { unsigned char *own entry; int count; };
struct iter { struct node *raw node; unsigned char *raw pos; };

// the cursor comes by pointer: raw
void del_at(struct node *n, unsigned char *raw *p) {
  unsafe n->entry = bk_delete(n->entry, *p, p);
  n->count--;
}

void del_at_checked(struct node *n, unsigned char *raw *p) {
  n->entry = bk_delete(n->entry, *p, p); // expect-error: making a borrow of raw pointer // expect-error: 'p' points to a raw pointer, but is used here as a pointer to a borrowed one
  n->count--;
}

void del_next(struct iter *it) {
  unsafe struct node *mut(_) n = it->node;
  del_at(n, &it->pos);
}

// a local cursor next to its buffer: checked
void del_first(struct node *n) {
  unsigned char *p = bk_first(n->entry);
  n->entry = bk_delete(n->entry, p, &p);
  n->count--;
}

void del_first_stale(struct node *n) {
  unsigned char *p = bk_first(n->entry);
  unsigned char *q = p;
  n->entry = bk_delete(n->entry, p, &p); // expect-error: cannot move out of 'n->entry' because it is borrowed
  n->count += q[0];
}
