// d05 DECIDED (narrowed): the unsafe statement permits only what unsafe is
// for: [raw-deref], the [untracked-*] errors and an unused result. Every
// other error in the statement is reported. Blocks, functions and files
// still report nothing inside: their documented use is vouching for code
// lendle can't check (an arena's internals, a trusted signature).
//
// d05 BY DESIGN (documented: "unsafe stmt; ... no diagnostics inside"),
// reported because the unsafe statement makes it bite: `unsafe` quiets
// every diagnostic located in the statement, not only [raw-deref]. A
// statement marked unsafe for one raw dereference also hides a leak, a
// use after free or a double free of ordinary owners that happens to be
// reported on it.
//
//   (a) `unsafe return l->tail->value;` hides the leak of a local
//       buffer: leaks are reported at the return that ends the scope.
//   (b) `unsafe l->tail->label = name;` after `free(name)`: the use of
//       the freed owner is in the unsafe statement.
//   (c) for contrast: the same with the raw read split off into its own
//       statement is reported.
// With unsafe blocks and functions this was a known trade ("keep it
// small"). The raw model asks for an `unsafe` on each statement that
// follows a back link, typically one per list operation, and those
// statements also carry ordinary owners.
//
// Rust: `unsafe` adds five permissions and removes no check. A move, a
// borrow or a drop inside `unsafe { }` is checked as outside; the twin's
// use-after-move inside an unsafe block is E0382.
// A narrower rule that keeps today's code working: an unsafe STATEMENT
// quiets [raw-deref] (and the conversions that need it) only; blocks and
// functions stay as they are. Or report scope-end leaks at the variable's
// declaration when the scope's exit is inside an unsafe statement.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

struct node {
  struct node *raw prev;
  struct node *own next;
  const char *raw label;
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
  n->label = NULL;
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

// (a) the leak of `scratch` is reported at the return, which is unsafe
static int last_value(const struct list *l) {
  char *own scratch = malloc(32);
  if (!scratch)
    return 0;
  snprintf(scratch, 32, "%p", (void *)l);
  unsafe return l->tail->value; // expect-error: 'scratch' leaks
}

// (b) a freed owner used in the unsafe statement
static void label_last(struct list *l, const char *s) {
  char *own name = strdup(s);
  free(name);
  unsafe l->tail->label = name; // expect-error: use of 'name' after it was freed
}

// (c) split: reported
static int last_value_split(const struct list *l) {
  char *own scratch = malloc(32);
  if (!scratch)
    return 0;
  snprintf(scratch, 32, "%p", (void *)l);
  int v;
  unsafe v = l->tail->value;
  return v; // expect-error: 'scratch' leaks
}

int main(int argc, char **argv) {
  struct list l = {NULL, NULL};
  push(&l, 1);
  int r = 0;
  if (argc == 1)
    r = last_value(&l);
  else if (argc == 2) {
    label_last(&l, argv[0]);
    unsafe r = l.tail->label[0];
  } else
    r = last_value_split(&l);
  clear_nodes(&l);
  printf("%d\n", r);
  return 0;
}
