// f27 FIXED: `unsafe` in a macro body covers the statement or block it
// starts, in each use of the macro.
//
// f27 FALSE POSITIVE (usability): `unsafe` written inside a function-like
// macro's body applies to nothing. The statement or block after it is
// still checked, each use of the macro gets a warning ("'unsafe' here
// applies to nothing") and the [raw-deref] errors.
//
// The code that follows raw links is the code C projects put in macros:
// LIST_INSERT / LIST_REMOVE, list_for_each, rb_parent(), container
// accessors. The raw-pointer guide's advice is "write `unsafe` before the
// statement"; inside a macro that can't be done:
//   (a) a statement:   #define SET_PREV(n, p) do { unsafe (n)->prev = (p); } while (0)
//   (b) a block:       #define VALUE_OF(p) ({ int v_; unsafe { v_ = (p)->value; } v_; })
//   (c) what works: `unsafe` at the use site, in front of the whole macro
//       statement (and then the macro's own `unsafe` still warns), or an
//       object-like alias (#define UNSAFE unsafe, f15).
// With (c) the unsafe region is the caller's whole statement, arguments
// included, which is wider than the macro author meant.
//
// Rust: macro_rules! bodies can contain `unsafe { }`; the twin compiles.
// Matrix: raw_* puts the unsafe statement "in each position" of a
// function body. Missing: the same inside a macro expansion (object-like
// alias, function-like body, argument).
// Cause: tool/Frontend.cpp unsafeStmt() / unsafeBlock(): the pragma's
// location and the statement's begin are compared as expansion locations
// (`skipBlank(U, lo) == lo` over the file's text). Everything a
// function-like macro expands to has the one expansion location of its
// use, so the `unsafe` is never "right before" the statement. Comparing
// spelling locations inside the macro's definition would find it.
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

#define SET_PREV(n, p) \
  do { \
    unsafe (n)->prev = (p); \
  } while (0)
#define VALUE_OF(p) \
  ({ \
    int v_; \
    unsafe { v_ = (p)->value; } \
    v_; \
  })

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
  l->tail = NULL;
}

// (a) correct: the macro's own unsafe should cover its one statement
static void relink(struct node *raw a, struct node *raw b) {
  SET_PREV(a, b);
}

// (b) correct: an unsafe block in a statement-expression macro
static int last_value(const struct list *l) {
  return l->tail ? VALUE_OF(l->tail) : 0;
}

// (c) the way around: unsafe at the use site
static void relink_ok(struct node *raw a, struct node *raw b) {
  unsafe SET_PREV(a, b);
}

int main(void) {
  struct list l = {NULL, NULL};
  push(&l, 1);
  push(&l, 2);
  relink(l.tail, l.head);
  relink_ok(l.tail, l.head);
  printf("%d\n", last_value(&l));
  clear_nodes(&l);
  return 0;
}
