// h77 FIXED: a pointer to a pointer says what its slot holds. A pointer
// to a raw slot used as a pointer to a borrowed one (a declaration, an
// assignment, an argument, a cast, a decayed array, a result, &raw_local)
// is [raw-deref] outside unsafe: "'pp' points to a raw pointer, but is
// used here as a pointer to a borrowed one".
//
// h77 HOLE (silent; a missing matrix dimension): a pointer to a raw slot
// converts to a pointer to a plain (borrowed) slot, and what is read
// through that is a borrow. A raw pointer is then dereferenced with no
// `unsafe` anywhere.
//
// [raw-deref] is decided by the annotation on the pointer being
// dereferenced. `&l->tail` has type `struct node *raw *`; C lets it
// convert to `struct node **` (annotate_type attributes don't take part in
// type compatibility), and from then on `*pp` is an ordinary borrow:
//   (a) a local:            struct node **pp = &l->tail; (*pp)->value
//   (b) an argument:        first(&l->tail)   with first(struct node **)
//   (c) a cast:             (*(struct node **)&l->tail)->value
//   (d) an array of raw pointers, by decay:   first(handles)
//   (e) a result:           struct node **slot_of(l) { return &l->tail; }
//   (f) a raw local's address:   struct node **pp = &r;
// Each reads through the tail after the node it points to is freed: a
// stale back link is by design unseen, but only because following it
// "needs unsafe". Here nothing does.
//
// Rust: `&mut l.tail` is `&mut *mut Node`; where `&mut &mut Node` (or
// `&&Node`) is expected that is E0308, mismatched types. Getting from
// one to the other takes a transmute or a raw dereference, both unsafe.
// Matrix: raw_* dereferences a raw pointer "in each place it can live and
// in each spelling" and makes borrows of one "in each position", always
// for the pointer itself. Missing: the same one level up, a pointer TO a
// raw slot against a pointer to a slot of another kind (borrow, owner),
// in each conversion position (declaration, assignment, argument, cast,
// return, decay, function pointer type). h37 was this dimension for
// owners (`&owner` as `T **`), and its check is the only one there is.
// Cause: core/analyze.c raw_convert() compares only the outer pointer
// (`ann_raw(to)` against raw_source(value)); nothing compares
// `inner_kind`. check_raw()'s dereference test asks raw_lval() for the
// annotation of `*pp`, which is the declared pointee type of pp: plain.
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

// frees every node and forgets to reset the tail: by design unseen
static void clear_nodes(struct list *clear l) {
  struct node *own n = l->head;
  l->head = NULL;
  while (n) {
    struct node *own next = n->next;
    free(n);
    n = next;
  }
}

static int first(struct node **pp) { return (*pp)->value; }

// (a) a local pointer to the raw slot
static int via_local(struct list *l) {
  struct node **pp = &l->tail; // expect-error: points to a raw pointer, but is used here as a pointer to
  return (*pp)->value;
}

// (b) an argument
static int via_argument(struct list *l) {
  return first(&l->tail); // expect-error: points to a raw pointer, but is used here as a pointer to
}

// (c) a cast
static int via_cast(struct list *l) {
  return (*(struct node **)&l->tail)->value; // expect-error: points to a raw pointer, but is used here as a pointer to
}

// (d) an array of raw pointers, by decay
static int via_decay(struct list *l) {
  struct node *raw handles[2] = {l->tail, NULL};
  return first(handles); // expect-error: points to a raw pointer, but is used here as a pointer to
}

// (e) a result
static struct node **slot_of(struct list *l) {
  return &l->tail; // expect-error: points to a raw pointer, but is used here as a pointer to
}
static int via_result(struct list *l) {
  struct node **pp = slot_of(l);
  return (*pp)->value;
}

// (f) the address of a raw local
static int via_raw_local(struct list *l) {
  struct node *raw r = l->tail;
  struct node **pp = &r; // expect-error: points to a raw pointer, but is used here as a pointer to
  return (*pp)->value;
}

// for contrast: the pointer itself is refused in every one of these positions
static int direct(struct list *l) {
  struct node *mut(_) n = l->tail; // expect-error: making a borrow of raw pointer 'l->tail' needs unsafe
  return n->value + l->tail->value; // expect-error: dereferencing raw pointer 'l->tail' needs unsafe
}

int main(int argc, char **argv) {
  (void)argv;
  struct list l = {NULL, NULL};
  push(&l, 1);
  push(&l, 2);
  int r = direct(&l);
  clear_nodes(&l); // l.tail now dangles
  switch (argc) {
  case 1: r += via_local(&l); break;
  case 2: r += via_argument(&l); break;
  case 3: r += via_cast(&l); break;
  case 4: r += via_decay(&l); break;
  case 5: r += via_result(&l); break;
  default: r += via_raw_local(&l); break;
  }
  clear_nodes(&l);
  printf("%d\n", r);
  return 0;
}
