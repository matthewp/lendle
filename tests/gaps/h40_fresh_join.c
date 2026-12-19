// h40 HOLE (fixed) (leak only): "this pointer is fresh from malloc, its fields hold nothing"
// is a may-fact that is unioned at joins. If one path mallocs and the other gets a
// filled-in object, the fields count as uninitialized on both, and the leak is missed.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

struct node { char *own name; };

static struct node *own node_make(const char *s) {
  struct node *own n = malloc(sizeof *n);
  if (!n) exit(1);
  n->name = strdup(s);
  return n;
}

int main(int argc, char **argv) {
  (void)argv;
  struct node *own n;
  if (argc > 1) {
    n = malloc(sizeof *n);
    if (!n)
      return 1;
  } else {
    n = node_make("leaked");
  }
  free(n); // on the node_make path this leaks n->name; alone, that path is reported // expect-error: freeing 'n' leaks 'n->name'
  return 0;
}
