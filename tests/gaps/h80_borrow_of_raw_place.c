// h80 FIXED: a borrow an unsafe statement makes of a place reached through
// a raw pointer names no place of this function (its alias set is
// unknown), so it is checked from there on as one made of the raw value:
// its owned fields are its own places, with the put-back duty.
//
// h80 HOLE (silent; a bug in existing logic, r30's fix covers one
// spelling): a borrow made in an `unsafe` statement from a PLACE reached
// through a raw pointer is not "checked from there on". Checked code that
// follows may free its owned fields twice, move them out and not put them
// back, with no diagnostic.
//
// docs/core.md: "`unsafe struct node *mut(_) n = r;` ... from there on it
// is checked as a borrowed parameter is: its owned fields are its own
// places, with the put-back duty". That holds when the initializer is the
// raw pointer's value (r, a raw field, a cast, `?:`, a call's raw
// result). It does not when the initializer goes through the raw pointer:
//   (a) the next node, from a raw handle:   n = h->next        (an owned field)
//   (b) a pointer to the owning link:       slot = &p->left    (struct tn *own *)
//   (c) a member struct:                    in = &p->sub
//   (d) `&*p`, `&p[1]`
// (Pointer arithmetic on p, which is what container_of does, has the
// same effect by another route: see k12.) The correct code is refused
// too: after `free(n->data)`, the put-back `n->data = NULL` is reported
// as overwriting an owner (child_reset below), because the place always
// reads "holds an owner".
// (b) is how a tree or a hash chain is edited, and what the docs suggest
// for unlinking ("take the node from the link that owns it"): the one
// unsafe statement makes the slot, and the take, the free and the
// put-back after it are meant to be the checked part.
//
// Rust: `let n: &mut Node = unsafe { &mut *(*h).next };` is an ordinary
// `&mut` afterwards. `drop(n.data); drop(n.data)` is E0382 (and E0507:
// can't move out from behind a reference at all).
// Matrix: raw_* has `borrow_fields` / `borrow_twice` for
// `unsafe T *mut(_) n = r;` only. Missing: what the borrow is made from
// (the raw value, an owned field behind it, the address of a field or
// member struct behind it, `&*`, an element, arithmetic) crossed with the
// ownership primitives on the borrow.
// Cause: core/analyze.c: the borrow's alias entry is the exact place the
// initializer names, and that place has `rawd` set (it is reached through
// a raw dereference), so every state read gives INIT and every move or
// free returns early ("out of memory reached through a raw pointer:
// unsafe code's business", lines ~1216, ~1250, ~3528). r30's fix drops
// the alias when the initializer's VALUE is raw (`v->rawp`, aliases()
// returns ALIAS_UNKNOWN); a place behind a raw pointer still gets its
// exact entry. The alias of a borrow made in unsafe code from a `rawd`
// place should be forgotten the same way.
#include <stdio.h>
#include <stdlib.h>
#include "lendle.h"

struct in {
  int *own data;
};
struct tn {
  struct tn *raw parent;
  struct tn *own left;
  struct in sub;
  int *own data;
};

static struct tn *own tn_new(void) {
  struct tn *own n = malloc(sizeof *n);
  if (!n)
    exit(1);
  n->parent = NULL;
  n->left = NULL;
  n->sub.data = malloc(sizeof(int));
  n->data = malloc(sizeof(int));
  return n;
}
static void tn_free(struct tn *own n) {
  if (!n)
    return;
  tn_free(n->left);
  free(n->sub.data);
  free(n->data);
  free(n);
}

// (a) the child, borrowed through a raw handle to its parent
static void child_twice(struct tn *raw h) {
  unsafe struct tn *mut(_) n = h->left;
  free(n->data);
  free(n->data); // expect-error: double free of 'n->data'
} // expect-error: is moved out of a borrowed struct and not replaced

// ...and the correct version is refused: the place always reads "holds an
// owner", so the put-back looks like an overwrite
static void child_reset(struct tn *raw h) {
  unsafe struct tn *mut(_) n = h->left;
  free(n->data);
  n->data = NULL;
}

// (b) the owning link, then checked code on it
static void slot_twice(struct tn *raw p) {
  unsafe struct tn *own *slot = &p->left;
  struct tn *own a = *slot;
  struct tn *own b = *slot; // expect-error: use of moved value
  tn_free(a);
  tn_free(b);
} // expect-error: is moved out of a borrowed struct and not replaced
static void slot_not_put_back(struct tn *raw p) {
  unsafe struct tn *own *slot = &p->left;
  tn_free(*slot);
} // expect-error: is moved out of a borrowed struct and not replaced

// (c) a member struct
static void member_twice(struct tn *raw p) {
  unsafe struct in *mut(_) in = &p->sub;
  free(in->data);
  free(in->data); // expect-error: double free of 'in->data'
} // expect-error: is moved out of a borrowed struct and not replaced

// (d) &*p
static void addr_deref_twice(struct tn *raw p) {
  unsafe struct tn *mut(_) n = &*p;
  free(n->data);
  free(n->data); // expect-error: double free of 'n->data'
} // expect-error: is moved out of a borrowed struct and not replaced

// for contrast: the raw value itself gives a checked borrow (r30)
static void value_twice(struct tn *raw p) {
  unsafe struct tn *mut(_) n = p;
  free(n->data);
  free(n->data); // expect-error: double free of 'n->data'
  n->data = NULL;
}
static void value_reset(struct tn *raw p) {
  unsafe struct tn *mut(_) n = p;
  free(n->data);
  n->data = NULL;
}

int main(int argc, char **argv) {
  (void)argv;
  struct tn *own root = tn_new();
  tn_free(root->left);
  root->left = tn_new();
  root->left->parent = root;
  switch (argc) {
  case 7: child_reset(root); break;
  case 8: value_reset(root); break;
  case 1: child_twice(root); break;
  case 2: slot_twice(root); break;
  case 3: slot_not_put_back(root); break; // root->left dangles: freed again below
  case 4: member_twice(root); break;
  case 5: addr_deref_twice(root); break;
  default: value_twice(root); break;
  }
  tn_free(root);
  return 0;
}
