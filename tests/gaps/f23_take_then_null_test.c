// f23 FIXED: an owned local remembers the place it was taken from; a NULL
// test of it discharges the put-back duty on the null branch (nothing was
// taken), and `l->head = n->next` puts back on the other.
//
// f23 FALSE POSITIVE: an owner moved out of a borrowed struct into a
// local, then tested for NULL. On the NULL path the field was NULL (it
// still is), yet lendle wants it "replaced".
//
//     struct node *own n = l->head;   // move out of *l
//     if (!n) return NULL;            // error: 'l->head' is moved out of a
//                                     // borrowed struct and not replaced
//     l->head = n->next;
// This is how pop, dequeue, take and every drain loop
// (`while ((n = l->head)) { l->head = n->next; ... }`) are written.
// Testing the field first (`if (!l->head) return NULL;`) is accepted, so
// the fact is derivable; it just isn't derived from the copy. lendle
// already follows this in the other direction ("a borrow holding an
// owner's exact value", README null tracking).
//
// Rust: `let n = l.head.take()?;` and `while let Some(n) = l.head.take()`
// are accepted. The C move leaves the old bits behind, so "moved from,
// and the value was NULL" is exactly Rust's None left by take().
// Matrix: `null_test__*` tests the place itself. Missing: a test of the
// variable an owner was just moved into, refining the moved-from place
// (field of a parameter, of a heap struct, a global).
// Likely cause: core/analyze.c null refinement knows `p == NULL` for the
// tested place and for a borrow variable equal to an owned place
// (S->same: "borrow variable -> the owned pointer place it equals"). A
// move into an owner isn't recorded there: after `n = l->head` the state
// of `l->head` is MOVED with no memory of "equal to n", so `!n` can't
// turn it into NUL. Keeping the pair (moved-from place, moved-to
// variable) until either changes would do it.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

struct node {
  char *own name;
  struct node *own next;
};
struct list {
  struct node *own head;
};
struct slot {
  char *own s;
};

static int push(struct list *l, const char *s) {
  struct node *own n = malloc(sizeof *n);
  if (!n)
    return -1;
  n->name = strdup(s);
  n->next = l->head;
  l->head = n;
  return 0;
}

static char *own pop(struct list *l) {
  struct node *own n = l->head;
  if (!n)
    return NULL;
  l->head = n->next;
  char *own s = n->name;
  free(n);
  return s;
}

static void drain(struct list *l) {
  struct node *own n;
  while ((n = l->head)) {
    l->head = n->next;
    free(n->name);
    free(n);
  }
}

static char *own take(struct slot *v) {
  char *own s = v->s;
  if (!s)
    return NULL;
  v->s = NULL;
  return s;
}

// accepted: the same loop and the same pop with the field tested first
static void list_free(struct list *drop l) {
  while (l->head) {
    struct node *own n = l->head;
    l->head = n->next;
    free(n->name);
    free(n);
  }
}

static char *own pop_ok(struct list *l) {
  if (!l->head)
    return NULL;
  struct node *own n = l->head;
  l->head = n->next;
  char *own s = n->name;
  free(n);
  return s;
}

int main(void) {
  struct list l = {NULL};
  push(&l, "a");
  push(&l, "b");
  push(&l, "c");
  char *own s = pop(&l);
  if (s)
    puts(s);
  free(s);
  s = pop_ok(&l);
  if (s)
    puts(s);
  free(s);
  drain(&l);
  struct slot v = {strdup("slot")};
  s = take(&v);
  if (s)
    puts(s);
  free(s);
  free(take(&v));
  list_free(&l);
  free(v.s);
  return 0;
}
