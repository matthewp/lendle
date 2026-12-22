// h79 FIXED: as h77, the other way round: a pointer to an owned or
// borrowed slot isn't a pointer to a raw slot outside unsafe, and function
// pointer types compare the slot kinds of their parameters.
//
// h79 HOLE (silent; the same missing dimension as h77, the other way
// round): a pointer to an owned or borrowed slot is accepted as a pointer
// to a raw slot. Storing through it is "a raw store: no loan, no move",
// so an owner is overwritten without a word and a checked borrow is
// re-pointed at whatever a raw pointer holds.
//
//   (a) a local view of the owning head:
//           struct node *raw *s = &l->head;  *s = r;
//       The head's node is lost (a leak), and the head now "owns" a node
//       its real owner will free too.
//   (b) a borrow's address given to set(struct node *raw *out, raw):
//       the borrow is then dereferenced in checked code. It points to a
//       freed node.
//   (c) the same store through a function pointer: set_raw has type
//       void(struct node *raw *, ...) and converts silently to
//       void (*)(struct node **, ...).
//   (d) for contrast, the one direction that IS checked: an owner's
//       address as an argument (h37's rule).
//
// Rust: `&mut l.head` is `&mut Option<Box<Node>>` and `&mut b` is
// `&mut &mut Node`; neither is a `&mut *mut Node` (E0308). Writing a raw
// pointer where a reference or a Box lives takes an unsafe conversion.
// Matrix: as h77. Function pointer types "compare the kind" of each
// parameter (check_fnconv), not the kind of what a `T **` parameter
// points to, except for owners (h37, t18 in the probes).
// Cause: core/analyze.c raw_convert() / check_fnconv() compare the outer
// pointer only. store() through `*s` sees a raw-annotated destination
// (the declared pointee of `s`) and returns before the overwrite and
// alias bookkeeping; the h37 check ("'x' is an owned pointer, but 'f' may
// store a borrowed one in it") runs for call arguments that are `&owner`,
// not for declarations, assignments or borrowed slots.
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
  l->tail = NULL;
}

static void set_raw(struct node *raw *out, struct node *raw r) { *out = r; }
typedef void (*set_fn)(struct node **, struct node *raw);

// (a) the owning head, seen as a raw slot and overwritten
static void repoint_head(struct list *l, struct node *raw r) {
  struct node *raw *s = &l->head; // expect-error: '&l->head' points to an owned pointer, but is used here as a pointer to a raw one
  *s = r;
}

// (b) a borrow re-pointed through a raw view of it
static int borrow_repointed(struct list *l, struct list *other) {
  struct node *n = l->head;
  if (!n)
    return 0;
  set_raw(&n, other->tail); // expect-error: '&n' points to a borrowed pointer, but is used here as a pointer to a raw one
  return n->value;
}

// (c) the same through a function pointer type that says "a borrowed slot"
static int through_fnptr(struct list *l, struct list *other) {
  set_fn f = set_raw; // expect-error: parameter 1 points to a raw pointer in the function but not in the pointer type
  struct node *n = l->head;
  if (!n)
    return 0;
  f(&n, other->tail);
  return n->value;
}

// (d) checked: an owner's address as the argument
static void owner_argument(struct list *l, struct node *raw r) {
  set_raw(&l->head, r); // expect-error: '&l->head' points to an owned pointer, but is used here as a pointer to a raw one
}

int main(int argc, char **argv) {
  (void)argv;
  struct list l = {NULL, NULL}, other = {NULL, NULL};
  push(&l, 1);
  push(&l, 2);
  push(&other, 3);
  int r = 0;
  switch (argc) {
  case 1:
    repoint_head(&l, other.head); // l's two nodes leak; other's node has two owners
    break;
  case 2: {
    struct node *raw stale = other.tail;
    clear_nodes(&other);
    other.tail = stale; // a stale raw link: by design unseen
    r = borrow_repointed(&l, &other); // use after free, in checked code
    break;
  }
  case 3: {
    struct node *raw stale = other.tail;
    clear_nodes(&other);
    other.tail = stale;
    r = through_fnptr(&l, &other);
    break;
  }
  default:
    owner_argument(&l, NULL);
    break;
  }
  clear_nodes(&l);
  clear_nodes(&other);
  printf("%d\n", r);
  return 0;
}
