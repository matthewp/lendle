// r27 (third trial): a doubly linked list. The list
// owns its nodes through the forward chain (head, next); the back links
// (prev, tail) are raw pointers. Copying and storing a raw pointer is
// always allowed; reading through one, or making an owner or a borrow of
// it, needs unsafe. The forward chain stays checked: a node leaked or
// freed twice is an error as before.
#include <stdlib.h>
#include "lendle.h"

struct node {
  struct node *raw prev;
  struct node *own next;
  int value;
};

struct list {
  struct node *own head;
  struct node *raw tail;
  unsigned long len;
};

void push_front(struct list *l, int v) {
  struct node *n = malloc(sizeof *n);
  if (!n)
    return;
  n->value = v;
  n->prev = NULL;
  if (l->head)
    l->head->prev = n; // a raw store: no loan, no move
  else
    l->tail = n;
  n->next = l->head;
  l->head = n;
  l->len++;
}

void push_back(struct list *l, int v) {
  struct node *n = malloc(sizeof *n);
  if (!n)
    return;
  n->value = v;
  n->next = NULL;
  n->prev = l->tail;
  struct node *raw old = l->tail;
  l->tail = n;
  if (l->head)
    unsafe old->next = n; // the old tail's next takes the node
  else
    l->head = n;
  l->len++;
}

// Popping the head is checked all the way: the head gives the node up
// and takes its successor.
int pop_front(struct list *l) {
  struct node *own n = l->head;
  if (!n)
    return 0;
  l->head = n->next;
  if (l->head)
    l->head->prev = NULL;
  else
    l->tail = NULL;
  l->len--;
  int v = n->value;
  free(n);
  return v;
}

int pop_front_twice(struct list *l) {
  struct node *own n = l->head;
  if (!n)
    return 0;
  l->head = n->next;
  free(n);
  free(n); // expect-error: double free of 'n' // expect-error: freeing 'n' leaks 'n->next', which it owns
  return 0;
}

// The tail is owned by its predecessor's next (or the head): take it from
// there, and it is a checked owner again. Its own next is NULL, which only
// the list's shape says: that free is trusted.
int pop_back(struct list *l) {
  struct node *raw t = l->tail;
  if (!t)
    return 0;
  unsafe struct node *raw p = t->prev;
  struct node *own n;
  if (p) {
    unsafe n = p->next;
    unsafe p->next = NULL;
  } else {
    n = l->head;
    l->head = NULL;
  }
  l->tail = p;
  l->len--;
  int v = n->value;
  // A tail's next is NULL, which lendle can't see: vouch for it with a
  // block (an unsafe statement only permits raw pointers).
  unsafe { free(n); }
  return v;
}

int sum_back(const struct list *l) {
  int s = 0;
  for (struct node *n = l->tail; n; n = n->prev) // expect-error: dereferencing raw pointer 'n' needs unsafe
    s += n->value; // expect-error: dereferencing raw pointer 'n' needs unsafe
  return s;
}

int sum_back_ok(const struct list *l) {
  int s = 0;
  for (struct node *n = l->tail; n;) {
    unsafe {
      s += n->value;
      n = n->prev;
    }
  }
  return s;
}

int sum(const struct list *l) {
  int s = 0;
  for (const struct node *n = l->head; n; n = n->next)
    s += n->value;
  return s;
}

void list_clear(struct list *clear l) {
  struct node *own n = l->head;
  l->head = NULL;
  while (n) {
    struct node *own next = n->next;
    free(n);
    n = next;
  }
  l->tail = NULL;
  l->len = 0;
}

void list_clear_leaky(struct list *clear l) {
  struct node *own n = l->head;
  l->head = NULL;
  while (n) {
    struct node *own next = n->next;
    n = next; // expect-error: assigning to 'n' leaks the owned pointer it held
  }
  l->tail = NULL;
  l->len = 0;
}

// The "make it a borrow" step: one unsafe declaration, then checked.
int last(const struct list *l) {
  unsafe const struct node *ref(_) t = l->tail;
  return t ? t->value : 0;
}

void bad_free_tail(struct list *l) {
  free(l->tail); // expect-error: making an owner of raw pointer 'l->tail' needs unsafe
}

struct node *ref(l) bad_tail_ref(struct list *l) {
  return l->tail; // expect-error: making a borrow of raw pointer 'l->tail' needs unsafe
}

int main(void) {
  struct list l = {NULL, NULL, 0};
  push_front(&l, 1);
  push_back(&l, 2);
  int r = sum(&l) + sum_back(&l) + sum_back_ok(&l) + last(&l) + pop_back(&l) + pop_front(&l);
  list_clear(&l);
  return r;
}
