// Raw pointers (T *raw): no ownership, no loan. Storing and copying one is
// free; reading through one, or making an owner or a borrow of one, needs
// unsafe (a block, a function, or `unsafe` before one statement).
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include "lendle.h"

struct node { struct node *raw prev; struct node *own next; int *own data; int v; };
struct list { struct node *own head; struct node *raw tail; };

int deref_forms(struct node *raw n, int *raw a) {
  int s = n->v;    // expect-error: dereferencing raw pointer 'n' needs unsafe
  s += (*n).v;     // expect-error: dereferencing raw pointer 'n' needs unsafe
  s += a[1];       // expect-error: dereferencing raw pointer 'a' needs unsafe
  s += *(a + 2);   // expect-error: dereferencing raw pointer 'a + ...' needs unsafe
  unsafe s += n->v + a[0];
  return s;
}

// copying, comparing, storing, and arithmetic on the integer are free
uintptr_t free_ops(struct list *l, struct node *raw n) {
  struct node *raw m = n;
  l->tail = m;
  if (m == l->tail && m != NULL)
    return (uintptr_t)m;
  return 0;
}

// a local given a raw pointer is raw (as `let p = n.prev` in Rust)
int inferred(struct node *n) {
  struct node *p = n->prev;
  return p ? p->v : 0; // expect-error: dereferencing raw pointer 'p' needs unsafe
}

void conversions(struct list *l, struct node *raw n) {
  int *own o = (int *)n;  // expect-error: making an owner of raw pointer 'n' needs unsafe
  struct node *b = l->tail; // inferred raw: fine
  const struct node *ref(_) r = n; // expect-error: making a borrow of raw pointer 'n' needs unsafe
  free(n); // expect-error: making an owner of raw pointer 'n' needs unsafe
  printf("%p\n", (void *)n); // expect-error: making a borrow of raw pointer 'n' needs unsafe
  printf("%lx\n", (unsigned long)(uintptr_t)n); // an integer: fine
  free(o);
  (void)b; (void)r;
}

// the statement form: one statement of a block, an if/else branch or a
// loop body; a declaration it makes stays in scope
int statements(struct list *l, int k) {
  int s = 0;
  unsafe const struct node *ref(_) t = l->tail;
  if (t)
    s += t->v;
  if (k)
    unsafe s += l->tail->v;
  else
    unsafe s -= l->tail->v;
  for (struct node *raw n = l->tail; n;)
    unsafe n = n->prev;
  s += l->tail->v; // expect-error: dereferencing raw pointer 'l->tail' needs unsafe
  return s;
}

// what a raw pointer points to has no duties: an owner stored through one
// is gone from this function's hands, and nothing is checked there
void store_through(struct node *raw n) {
  struct node *own x = malloc(sizeof *x);
  if (!x)
    return;
  x->next = NULL;
  x->data = NULL;
  unsafe n->next = x;
}

// an owner copied into a raw place stays owned where it was
void copy_owner(struct list *l) {
  struct node *own x = malloc(sizeof *x);
  if (!x)
    return;
  x->next = NULL;
  l->tail = x;
} // expect-error: 'x' leaks

// a borrow made from a raw pointer is checked like a borrowed parameter
void borrow_from_raw(struct node *raw r) {
  unsafe struct node *mut(_) n = r;
  int *own d = n->data;
  free(d);
} // expect-error: 'n->data' is moved out of a borrowed struct and not replaced

// raw goes with no other annotation
struct bad { int *raw own p; }; // expect-error: 'raw' on 'p' can't go with
