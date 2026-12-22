// b16 FIXED: a raw value stays raw through integers: casts, arithmetic,
// bit operations and `?:` on the integer, back to a pointer. (An integer
// kept in a variable first is k13, still open.)
//
// b16 BYPASS of [raw-deref] (silent; inside the "laundered pointers"
// limitation, but in the one form lendle says it follows): a raw pointer
// cast to an integer and back IN ONE EXPRESSION is dereferenced without
// `unsafe`.
//
// tests/gaps/h23: "A cast chain in one expression, (char *)(uintptr_t)p,
// is tracked; going through a variable is not." That is true of the
// dataflow (an owner or a borrow keeps its state through the chain). The
// raw check is a separate, syntactic pass and stops at the first cast
// that isn't pointer-to-pointer:
//   (a) ((struct node *)(uintptr_t)l->tail)->value
//   (b) the same with tag bits masked off, as a tagged-pointer macro does
//   (c) for contrast, through pointer casts only: refused
// Tagged pointers (colour bits of a tree node's parent link, a "marked"
// bit in a lock-free list) are where raw pointers and integer casts meet
// in real code, and `untag(p)->field` is the idiom.
//
// Rust: `(l.tail as usize & !1) as *mut Node` is still a raw pointer;
// dereferencing it needs `unsafe` (E0133).
// Matrix: raw_* "spellings" cover `->`, `*`, `[]`, arithmetic, a cast,
// `?:` and a comma. Missing: a cast through an integer type.
// Cause: core/analyze.c raw_source(): `if (n->op != LENDLE_C_NOOP &&
// n->op != LENDLE_C_BITCAST) return false;` ends the walk at
// pointer-to-integer and integer-to-pointer casts. Rust's rule is
// simpler and fails closed: an integer made into a pointer is raw.
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include "lendle.h"

struct node {
  struct node *raw prev; // low bit: a mark
  struct node *own next;
  int value;
};
struct list {
  struct node *own head;
  struct node *raw tail;
};
#define UNTAG(p) ((struct node *)((uintptr_t)(p) & ~(uintptr_t)1))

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
  return ((struct node *)(uintptr_t)l->tail)->value; // expect-error: dereferencing raw pointer 'l->tail' needs unsafe
}
static int through_untag(const struct list *l) {
  return UNTAG(l->tail)->value; // expect-error: dereferencing raw pointer 'l->tail' needs unsafe
}
static int through_pointer_casts(const struct list *l) {
  return ((struct node *)(void *)l->tail)->value; // expect-error: dereferencing raw pointer 'l->tail' needs unsafe
}

int main(int argc, char **argv) {
  (void)argv;
  struct list l = {NULL, NULL};
  push(&l, 1);
  push(&l, 2);
  int r = through_pointer_casts(&l);
  clear_nodes(&l); // the tail is stale: by design unseen, as long as following it needs unsafe
  r += argc == 1 ? through_integer(&l) : through_untag(&l);
  printf("%d\n", r);
  return 0;
}
