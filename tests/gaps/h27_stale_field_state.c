// The state recorded for n->name stays behind when the borrowed cursor n
// moves to another node, so the next node's field is taken to be null.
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

// The second node's old name leaks: no "assigning to 'n->name' leaks".
void rename_second(struct list *l) {
  struct node *n = l->head;
  if (!n || !n->next)
    return;
  free(n->name);
  n->name = NULL; // first node: now null
  n = n->next;    // second node, but 'n->name' still counts as null
  n->name = strdup("x"); // expect-error: assigning to 'n->name' leaks the owned pointer it held
}
