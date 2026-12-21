// r28 (third trial): raw pointers in contracts. A raw parameter
// lends and moves nothing, so a call may pass a node with its list
// (f(l, l->head), which a borrow can't do) and the callee may unlink and
// free the node it was handed (list_del, which no contract could say):
// it takes the node from the link that owns it. A raw result has no
// lifetime. Function pointer types must agree: raw against a borrow or an
// owner is a mismatch, except that a function taking raw may be called
// through a type that passes a borrow.
#include <stdlib.h>
#include "lendle.h"

struct node { struct node *raw prev; struct node *own next; int value; };
struct list { struct node *own head; struct node *raw tail; };

// the node comes by raw pointer: the head, or another node's next, owns it
void del_node(struct list *l, struct node *raw n) {
  unsafe struct node *raw p = n->prev;
  unsafe struct node *raw next = n->next;
  struct node *own self;
  if (p) {
    unsafe self = p->next;
    unsafe p->next = self->next;
  } else {
    self = l->head;
    l->head = self->next;
  }
  if (next)
    unsafe next->prev = p;
  else
    l->tail = p;
  free(self);
}

void del_node_leaky(struct list *l, struct node *raw n) {
  unsafe struct node *raw p = n->prev;
  struct node *own self;
  if (p) {
    unsafe self = p->next;
    unsafe p->next = NULL;
  } else {
    self = l->head;
    l->head = NULL;
  }
  l->tail = p;
  free(self); // expect-error: freeing 'self' leaks 'self->next', which it owns
}

void del_head(struct list *l) {
  if (l->head)
    del_node(l, l->head); // a raw argument: no loan of l
}

struct node *raw find(struct list *l, int v) {
  for (struct node *n = l->head; n; n = n->next)
    if (n->value == v)
      return n; // a borrow read as raw: allowed
  return NULL;
}

int use_found(struct list *l) {
  struct node *raw n = find(l, 3);
  l->tail = NULL; // n holds no loan of l
  return n != NULL; // comparing raw pointers needs nothing
}

int read_found(struct list *l) {
  struct node *raw n = find(l, 3);
  return n ? n->value : 0; // expect-error: dereferencing raw pointer 'n' needs unsafe
}

typedef void (*del_fn)(struct list *, struct node *);
typedef void (*del_raw_fn)(struct list *, struct node *raw);
typedef void (*del_own_fn)(struct list *, struct node *own);
void del_borrowed(struct list *l, struct node *n);

void pointers(void) {
  del_fn a = del_node; // raw in the function, a borrow in the type: fine
  del_raw_fn b = del_node;
  del_raw_fn c = del_borrowed; // expect-error: del_borrowed
  del_own_fn d = del_node; // expect-error: del_node
  (void)a; (void)b; (void)c; (void)d;
}

// raw goes with nothing else
void mixed(struct node *raw own n); // expect-error: 'raw' on 'n' can't go with
