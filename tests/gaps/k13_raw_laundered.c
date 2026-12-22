// k13 STILL OPEN: making every integer variable turned into a pointer raw
// (Rust's rule) would also flag `(void *)(intptr_t)fd` handed to a
// callback, which is common C; left listed with h23.
//
// k13 KNOWN (silent; inside the listed limitations "laundered pointers"
// and "unions"): the listed ways for a pointer to lose its owner or
// borrow also lose `raw`, and what comes out is dereferenced in checked
// code. Reported because the raw rule is stated as fail closed ("making
// an owner or a borrow of one ... is an error outside unsafe code"), and
// these are the routes around it that need no new idea:
//   (a) an integer variable:   uintptr_t u = (uintptr_t)l->tail;
//                              struct node *n = (struct node *)u;  n->value
//   (b) memcpy of the pointer: memcpy(&n, &l->tail, sizeof n);     n->value
//   (c) a union member:        u.as_raw = l->tail;  u.as_borrow->value
//   (d) an out-only raw slot that the callee doesn't fill is read by the
//       caller (h57: only owned places have an "uninitialized" state).
// (The one-expression integer round trip is b16; a pointer to the raw
// slot is h77.)
//
// Rust: (a) an integer cast to a pointer is `*mut T`: dereferencing it is
// E0133. (b) ptr::copy / transmute are unsafe. (c) reading a union field
// is unsafe (E0133). (d) E0381, used binding isn't initialized.
// Listed: guide LIMITATIONS ("Laundered pointers: a pointer converted to
// an integer, or copied with memcpy, loses its owner or borrow";
// "Unions ... aren't supported"), tests/gaps h23, k03, h57.
// A cheap way to close (a) for raw and for everything else: treat every
// integer-to-pointer conversion as a raw pointer, as Rust does.
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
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
union view {
  struct node *raw as_raw;
  struct node *mut(static) as_borrow;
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

static int through_integer(const struct list *l) {
  uintptr_t u = (uintptr_t)l->tail;
  struct node *n = (struct node *)u;
  return n->value; // known-gap: dereferencing raw pointer
}
static int through_memcpy(const struct list *l) {
  struct node *n;
  memcpy(&n, &l->tail, sizeof n);
  return n->value; // known-gap: dereferencing raw pointer
}
static int through_union(const struct list *l) {
  union view u;
  u.as_raw = l->tail;
  return u.as_borrow->value; // known-gap: dereferencing raw pointer
}

static void find(struct node *raw *uninit out, const struct list *l, int v) {
  for (const struct node *n = l->head; n; n = n->next)
    if (n->value == v) {
      *out = (struct node *)n;
      return;
    }
} // known-gap: '*out'
static int found(const struct list *l, int v) {
  struct node *raw r;
  find(&r, l, v);
  return r != NULL; // an uninitialized read when v isn't there
}

int main(int argc, char **argv) {
  (void)argv;
  struct list l = {NULL, NULL};
  push(&l, 1);
  push(&l, 2);
  int r = 0;
  if (argc == 4) {
    r = found(&l, 3);
    clear_nodes(&l);
    printf("%d\n", r);
    return 0;
  }
  clear_nodes(&l); // the tail is stale: by design unseen, while following it needs unsafe
  switch (argc) {
  case 1: r = through_integer(&l); break;
  case 2: r = through_memcpy(&l); break;
  default: r = through_union(&l); break;
  }
  printf("%d\n", r);
  return 0;
}
