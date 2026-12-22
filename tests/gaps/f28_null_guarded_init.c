// f28 FIXED: on the edge where the owner is NULL, the uninitialized
// fields of the NULL block are forgotten, so `if (n) { init } return n;`
// is clean.
//
// f28 FALSE POSITIVE (not specific to raw pointers; found while writing
// list constructors for this round): a constructor that initializes the
// new object under `if (p)` and returns it either way is refused:
// "cannot move 'n' while 'n->next' is moved out or uninitialized".
//
//   struct node *own n = malloc(sizeof *n);
//   if (n) { n->next = NULL; n->data = NULL; }
//   return n;
// On the path where malloc failed n is NULL and has no fields; on the
// other they are set. The join keeps "fields uninitialized" from the
// NULL path. The early-return spelling (`if (!n) return NULL;`) is
// accepted, and so is calloc; `if (n) memset(n, 0, sizeof *n);`, a
// `goto out` over the initialization, and the same value stored to an
// out-parameter are refused like the first.
//
// Rust: `Box::new(Node { next: None, data: None })`, or with a fallible
// allocator `let n = try_alloc()?;`: there is no partly built value on
// the failure path. The twin (an Option built under `if let`) compiles.
// Matrix: the init group has "fresh memory, fields set, returned" on the
// straight path. Missing: the fields set under a NULL test of the owner
// (if (p) / if (p != NULL) / goto over), crossed with where the owner
// goes (return, out-parameter, field).
// Cause: core/analyze.c: a NULL test refines the owner's own bits (NUL on
// the false edge), but the field places under it keep their state; f23
// discharges a put-back duty on the NULL branch, and the same "a NULL
// owner has no fields" step is missing for fresh/uninitialized fields at
// the join (or at the test: on the edge where `n` is NULL, forget what
// is known below `*n`).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

struct node {
  struct node *own next;
  int *own data;
  int value;
};

static struct node *own node_new(int v) {
  struct node *own n = malloc(sizeof *n);
  if (n) {
    n->next = NULL;
    n->data = NULL;
    n->value = v;
  }
  return n;
}

static struct node *own node_new_zeroed(void) {
  struct node *own n = malloc(sizeof *n);
  if (n)
    memset(n, 0, sizeof *n);
  return n;
}

static void node_make(struct node *own *uninit out, int v) {
  struct node *own n = malloc(sizeof *n);
  if (n != NULL) {
    n->next = NULL;
    n->data = NULL;
    n->value = v;
  }
  *out = n;
}

// the same with a goto over the initialization
struct node *own node_new_goto(int v) {
  struct node *own n = malloc(sizeof *n);
  if (!n)
    goto out;
  n->next = NULL;
  n->data = NULL;
  n->value = v;
out:
  return n;
}

// still refused: a field left unset on the path where n isn't NULL
struct node *own node_new_partial(int v) {
  struct node *own n = malloc(sizeof *n);
  if (n) {
    n->next = NULL;
    n->value = v;
  }
  return n; // expect-error: cannot move 'n' while 'n->data' is moved out or uninitialized
}

// accepted: the early return
static struct node *own node_new_early(int v) {
  struct node *own n = malloc(sizeof *n);
  if (!n)
    return NULL;
  n->next = NULL;
  n->data = NULL;
  n->value = v;
  return n;
}

static void node_free(struct node *own n) {
  if (!n)
    return;
  free(n->data);
  node_free(n->next);
  free(n);
}

int main(void) {
  struct node *own a = node_new(1);
  struct node *own b = node_new_zeroed();
  struct node *own c;
  node_make(&c, 3);
  struct node *own d = node_new_early(4);
  printf("%d\n", (a != NULL) + (b != NULL) + (c != NULL) + (d != NULL));
  node_free(a);
  node_free(b);
  node_free(c);
  node_free(d);
  return 0;
}
