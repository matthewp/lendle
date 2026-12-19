// b04 BYPASS (h07): alias targets deeper than 6 projections are dropped, so an
// alias three links into a list (l->next->next->next) is not an alias at all.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

struct node { char *own name; struct node *own next; };

static struct node *own push(struct node *own rest, const char *name) {
  struct node *own n = malloc(sizeof *n);
  if (!n) exit(1);
  n->name = strdup(name);
  n->next = rest;
  return n;
}
static void list_free(struct node *own l) {
  struct node *own n = l;
  while (n) {
    struct node *own next = n->next;
    free(n->name);
    free(n);
    n = next;
  }
}

// frees a name it only borrows. With `n = l->next` this is reported;
// three links in, it isn't. (Writing the path out, free(l->next->next->next->name),
// is reported too.)
static void trim(struct node *l) {
  struct node *n = l->next->next->next;
  free(n->name);
} // expect-error: 'n->name' is moved out of a borrowed struct and not replaced before 'n' changes

int main(void) {
  struct node *own l = push(push(push(push(NULL, "d"), "c"), "b"), "a");
  trim(l);
  list_free(l); // double free of the fourth name
  return 0;
}
