// h81 FIXED: unnamed bit-fields take no initializer, in the front end's
// record layout and in the initializer walk.
//
// h81 HOLE (silent, with false positives beside it; a bug in existing
// logic): an unnamed bit-field in a struct shifts which field each
// initializer is taken for. An owner in the list is paired with the wrong
// field, or with the bit-field itself.
//
// C leaves unnamed bit-fields (`int : 0;`, `unsigned : 5;`, padding in a
// wire-format or register struct) out of initialization: `{a, b}` fills
// the first two NAMED members. lendle pairs the initializers with the
// struct's fields in declaration order, unnamed ones included, so every
// initializer after the bit-field is checked against the field before
// its own:
//   (a) struct { int : 0; char *own name; } x = {strdup(s)};
//       the owner is paired with the bit-field and dropped: x.name is
//       never "set", nothing leaks as far as lendle knows. Silent leak.
//   (b) a raw pointer initializing a borrowed field is paired with the
//       raw field before it: no [raw-deref], and the borrow is then
//       dereferenced in checked code.
//   (c) the false-positive side: correct code is refused ("cannot store
//       a borrowed pointer in owned ...", "use of uninitialized owned
//       pointer").
//
// Rust: no bit-fields; with the fields named in a struct literal there
// is no positional pairing to get wrong. (a) has no leak (the String is
// owned by the struct and dropped), (b) is E0308.
// Matrix: no row for initializer lists against structs with unnamed
// members.
// Cause: tool/Frontend.cpp recId() records every FieldDecl of a record
// (`for (const FieldDecl *F : Def->fields())`), unnamed bit-fields
// included, while clang's InitListExpr has no entry for them.
// core/analyze.c init_list() and raw_init() pair `rec->fields` with
// `inits.v[i++]`, and the front end's own walk for function pointer
// conversions (onConv, about line 2029) does the same. Skip
// isUnnamedBitField() fields when recording, or in each walk.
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

struct rec {
  int : 0;
  char *own name;
};
struct hdr {
  unsigned kind : 3;
  unsigned : 5;
  char *own name;
};
struct view {
  int id;
  int : 0;
  struct node *raw hint;
  struct node *mut(static) cur;
};

// (a) the owner is paired with the bit-field: a silent leak
static void leak(const char *s) {
  struct rec x = {strdup(s)};
  (void)x;
} // expect-error: 'x.name' leaks

// (b) a raw pointer becomes a borrow through the shifted pairing
static int raw_as_borrow(struct list *l) {
  struct view v = {1, l->tail, l->tail}; // expect-error: making a borrow of raw pointer
  return v.cur->value;
}

// (c) correct code, refused
static void fine(const char *s) {
  struct hdr h = {1, strdup(s)};
  free(h.name);
}

// (c') ...even with the field named
static void designated(const char *s) {
  struct rec x = {.name = strdup(s)};
  free(x.name);
}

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

int main(int argc, char **argv) {
  struct list l = {NULL, NULL};
  push(&l, 5);
  int r = 0;
  switch (argc) {
  case 1: leak(argv[0]); break;
  case 2:
    clear_nodes(&l); // l.tail is stale now: by design unseen; the checked read is the hole
    r = raw_as_borrow(&l);
    break;
  default:
    fine(argv[0]);
    designated(argv[0]);
    break;
  }
  clear_nodes(&l);
  return r == 12345;
}
