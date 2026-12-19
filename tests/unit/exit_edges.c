// The checks at return see the state on the edge to the exit, with the
// branch's null test applied.
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

struct sb {
  char *own data;
};
struct node {
  char *own name;
  struct node *own next;
};

void sb_free(struct sb *own b) {
  if (b) {
    free(b->data);
    free(b);
  }
}

void sb_free_neg(struct sb *own b) {
  if (!b)
    return;
  free(b->data);
  free(b);
}

void list_free(struct node *own l) {
  while (l) {
    struct node *own next = l->next;
    free(l->name);
    free(l);
    l = next;
  }
}

// the null edge is still the only one refined: freeing on the wrong branch leaks
void wrong_branch(char *own p) {
  if (!p) {
    free(p);
  }
} // expect-error: owned parameter 'p' leaks

void half(char *own p, int c) {
  if (p && c) {
    free(p);
  }
} // expect-error: owned parameter 'p' leaks
