// An owned field freed or moved out through a local pointer alias is never
// required to be put back: only parameter-rooted paths are checked at return.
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
struct sb {
  char *own data;
  size_t len;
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

// (a) free an owned field of the caller's first node through a cursor and
// leave it dangling
void wipe_first(struct list *l) {
  struct node *n = l->head;
  if (n)
    free(n->name);
} // expect-error: 'l->head->name' is moved out of a borrowed struct and not replaced before returning

// (b) steal an owned field through an alias: two owners afterwards
char *own steal(struct sb *b) {
  struct sb *a = b;
  return a->data; // expect-error: 'b->data' is moved out of a borrowed struct and not replaced before returning
}

// (c) free through an alias of a local owner, then free the owner
void alias_then_owner(void) {
  struct sb *b = sb_new("x");
  struct sb *a = b;
  free(a->data);
  sb_free(b); // frees b->data again // expect-error: cannot move 'b' while 'b->data' is moved out or uninitialized
}

// (d) the same through a pointer to a local struct value
void alias_of_local(void) {
  struct sb s = {strdup("x"), 1};
  struct sb *a = &s;
  free(a->data);
  free(s.data); // double free // expect-error: double free of 's.data'
}
