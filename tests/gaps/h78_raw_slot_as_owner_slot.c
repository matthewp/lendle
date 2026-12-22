// h78 FIXED: as h77, for a pointer to an owned slot.
//
// h78 HOLE (silent; the same missing dimension as h77): a pointer to a
// raw slot is accepted where a pointer to an OWNED slot is expected, so an
// owner is made of a raw pointer (or an owner is dropped into a raw slot,
// where it has no duties) with no `unsafe`.
//
//   (a) pop(&l->tail) with pop(struct node *own *slot): the callee takes
//       the tail as an owner and frees it; the forward chain still owns
//       that node and frees it again.
//   (b) the same through a local `struct node *own *pp = &l->tail`.
//   (c) an out-only owner, make(&it->name) with `char *own *uninit out`,
//       and libc's asprintf(&it->name, ...) / getline(&it->line, ...):
//       the allocation lands in a raw field. `it->name = strdup(s)` is
//       refused ("owned pointer ... is discarded (leak)"); through the
//       slot nothing is said and the memory leaks.
//
// Rust: `&mut l.tail` is `&mut *mut Node`, not `&mut Option<Box<Node>>`
// (E0308). A Box goes into a raw slot only through Box::into_raw, and
// comes out only through unsafe Box::from_raw.
// Matrix: as h77. "Makes owners ... of one in each position" covers the
// raw pointer itself (`free(l->tail)`: refused), not a pointer to its
// slot given to an `own *` parameter or local.
// Cause: core/analyze.c raw_convert() never looks at `inner_kind`. On
// the dataflow side call() applies the `T *own *` effect to the place the
// argument reaches; that place is a raw field, store() takes its early
// exit for raw places ("no loan, no move"), and the owner the callee put
// there is forgotten rather than refused.
#define _GNU_SOURCE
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
struct item {
  char *raw name; // points into somebody else's string, by design
  char *raw line;
  int id;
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

// takes the node out of the slot that owns it, and frees it
static void pop(struct node *own *slot) {
  struct node *own n = *slot;
  if (!n)
    return;
  *slot = n->next;
  free(n);
}

static void make(char *own *uninit out, const char *s) { *out = strdup(s); }

// (a) the raw tail given as the owning slot
static void pop_tail(struct list *l) {
  pop(&l->tail); // expect-error: points to a raw pointer, but is used here as a pointer to
}

// (b) the same through a local
static void pop_tail_local(struct list *l) {
  struct node *own *pp = &l->tail; // expect-error: points to a raw pointer, but is used here as a pointer to
  struct node *own n = *pp;
  if (!n)
    return;
  *pp = n->next;
  free(n);
}

// (c) owners dropped into raw slots
static void fill(struct item *it, const char *s) {
  make(&it->name, s); // expect-error: points to a raw pointer, but is used here as a pointer to
}
static void fill_printf(struct item *it) {
  if (asprintf(&it->name, "item-%d", it->id) < 0) // expect-error: points to a raw pointer, but is used here as a pointer to
    it->name = NULL;
}
static void fill_line(struct item *it, FILE *f) {
  size_t cap = 0;
  it->line = NULL;
  if (getline(&it->line, &cap, f) < 0) // expect-error: points to a raw pointer, but is used here as a pointer to
    it->line = NULL;
}

// for contrast: the pointer itself
static void direct(struct list *l, struct item *it, const char *s) {
  it->name = strdup(s); // expect-error: owned pointer returned by 'strdup' is discarded (leak)
  free(l->tail); // expect-error: making an owner of raw pointer 'l->tail' needs unsafe
}

int main(int argc, char **argv) {
  struct list l = {NULL, NULL};
  struct item it = {NULL, NULL, 7};
  push(&l, 1);
  push(&l, 2);
  switch (argc) {
  case 1: pop_tail(&l); break;        // double free in clear_nodes
  case 2: pop_tail_local(&l); break;  // double free in clear_nodes
  case 3: fill(&it, argv[0]); break;  // leak
  case 4: fill_printf(&it); break;    // leak
  case 5: {
    FILE *own f = fopen("/proc/self/status", "r");
    if (f) {
      fill_line(&it, f); // leak
      fclose(f);
    }
    break;
  }
  default: direct(&l, &it, argv[0]); break;
  }
  clear_nodes(&l);
  return it.name != NULL;
}
