// b17 FIXED: _Atomic conversions are no-ops for raw-ness: a raw pointer
// read from or stored into an _Atomic object is still raw.
//
// b17 BYPASS of [raw-deref] (silent; a type-spelling gap): a raw pointer
// read from an `_Atomic` object is dereferenced without `unsafe`.
//
//   (a) an atomic raw FIELD, the top of a lock-free stack:
//           struct stack { _Atomic(struct node *raw) top; };
//           s->top->value
//   (b) the same read into a local first:  struct node *n = s->top; n->value
//   (c) an atomic local given a raw pointer:
//           _Atomic(struct node *) p = l->tail;  p->value
// The same three with the `_Atomic` removed are refused, and so are raw
// pointers through typedef, typeof, auto, const, volatile and restrict.
// (h61 taught the ownership side to read deduced and atomic types; the
// raw check came later.) Lock-free code is where `_Atomic` and raw
// pointers meet.
//
// Rust: `AtomicPtr<Node>::load()` returns `*mut Node`; dereferencing it
// needs `unsafe` (E0133).
// Matrix: raw_* has no type-spelling row (typedef, typeof, auto, atomic,
// qualifiers) for a raw place or an inferred-raw local.
// Cause (likely): core/analyze.c raw_source(): reading an atomic lvalue
// isn't a plain lvalue-to-rvalue cast in clang's AST (CK_AtomicToNonAtomic
// wraps it), so the walk takes the "some other cast: not raw" exit, both
// for the dereference test and for the "local given a raw value"
// inference.
#include <stdio.h>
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
};

static void push(struct list *l, int v) {
  struct node *own n = malloc(sizeof *n);
  if (!n)
    exit(1);
  n->value = v;
  n->prev = NULL;
  if (l->head)
    l->head->prev = n;
  else
    l->tail = n;
  n->next = l->head;
  l->head = n;
}
static void clear_nodes(struct list *clear l) {
  struct node *own n = l->head;
  l->head = NULL;
  while (n) {
    struct node *own next = n->next;
    free(n);
    n = next;
  }
}

struct stack {
  _Atomic(struct node *raw) top;
};
static int atomic_field(struct stack *s) {
  return s->top->value; // expect-error: dereferencing raw pointer 's->top' needs unsafe
}
static int atomic_field_local(struct stack *s) {
  struct node *n = s->top;
  return n->value; // expect-error: dereferencing raw pointer 'n' needs unsafe
}
static int atomic_local(const struct list *l) {
  _Atomic(struct node *) p = l->tail;
  return p->value; // expect-error: dereferencing raw pointer 'p' needs unsafe
}
static int plain_local(const struct list *l) {
  struct node *p = l->tail;
  return p->value; // expect-error: dereferencing raw pointer 'p' needs unsafe
}

int main(int argc, char **argv) {
  (void)argv;
  struct list l = {NULL, NULL};
  push(&l, 1);
  int r = plain_local(&l);
  struct stack s;
  s.top = l.tail;
  clear_nodes(&l); // l.tail and s.top are stale: by design unseen
  r += argc == 1 ? atomic_field(&s) : argc == 2 ? atomic_field_local(&s) : atomic_local(&l);
  printf("%d\n", r);
  return 0;
}
