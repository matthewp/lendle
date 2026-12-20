// A field moved out or freed through a borrow whose target isn't known
// exactly (a call result, a void *, either of two places, a path too deep
// to follow) must be put back through it before the borrow changes or
// goes out of scope. An exact alias carries the move to the original.
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

struct sb {
  char *own data;
  size_t len;
};
struct node {
  char *own name;
  struct node *own next;
};

struct sb *own sb_new(const char *s) {
  struct sb *b = malloc(sizeof *b);
  if (!b)
    exit(1);
  b->data = strdup(s);
  b->len = strlen(s);
  return b;
}
void sb_free(struct sb *own b) {
  free(b->data);
  free(b);
}
struct sb *pick(struct sb *b) { return b; }

void call_result_put_back(struct sb *p) {
  struct sb *a = pick(p);
  free(a->data);
  a->data = strdup("y");
}

void call_result_stolen(struct sb *p) {
  struct sb *a = pick(p);
  free(a->data);
} // expect-error: 'a->data' is moved out of a borrowed struct and not replaced before 'a' changes

void reassigned_first(struct sb *p, struct sb *q) {
  struct sb *a = pick(p);
  free(a->data);
  a = q; // expect-error: 'a->data' is moved out of a borrowed struct and not replaced before 'a' changes
  a->len = 0;
}

void through_void(void *ctx) {
  struct sb *b = ctx;
  free(b->data);
  b->data = NULL;
}

void void_local(void) {
  struct sb *own b = sb_new("x");
  void *t = b;
  struct sb *a = t;
  free(a->data);
  sb_free(b); // expect-error: cannot move 'b' while 'b->data' is moved out
}

// either of two: the move stays on the alias, which must put it back
void either(struct sb *x, struct sb *y, int c) {
  struct sb *a = c ? x : y;
  free(a->data);
  a->data = strdup("z");
}

void either_stolen(struct sb *x, struct sb *y, int c) {
  struct sb *a = c ? x : y;
  free(a->data);
  a->len = 0;
} // expect-error: 'a->data' is moved out of a borrowed struct and not replaced before 'a' changes

// a cursor renaming every node: each field is put back before moving on
void rename_all(struct node *l) {
  for (struct node *n = l; n; n = n->next) {
    free(n->name);
    n->name = strdup("x");
  }
}

void rename_skip(struct node *l) {
  for (struct node *n = l; n; n = n->next) // expect-error: 'n->name' is moved out of a borrowed struct
    free(n->name);
} // expect-error: 'l->name' is moved out of a borrowed struct and not replaced before returning

// a borrowed parameter walked as a cursor
void param_cursor(struct node *l) {
  free(l->name);
  l = l->next; // expect-error: 'l->name' is moved out of a borrowed struct and not replaced before 'l' changes
  (void)l;
}

struct lifetimes(a) job {
  struct sb *mut(a) out;
};

void field_alias(struct sb *b) {
  struct LT(job, _) j = {b};
  free(j.out->data);
  j.out->data = NULL;
}

// (j.out is followed as an alias of b: the obligation is b's)
void field_alias_stolen(struct sb *b) {
  struct LT(job, _) j = {b};
  free(j.out->data);
} // expect-error: 'b->data' is moved out of a borrowed struct and not replaced before returning
