// f09 FALSE POSITIVE: a function whose last statement is `if (p) { ...free(p); }`
// or `while (p) { ... }` on an owned parameter. The checks at return use the state
// before the null test is applied, so the parameter "leaks". An explicit `return;`
// after it, or a local copy of the parameter, makes the report go away.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

struct sb { char *own data; };
struct node { char *own name; struct node *own next; };

// (a) the null-safe destructor
static void sb_free(struct sb *own b) {
  if (b) {
    free(b->data);
    free(b);
  }
} // reported: owned parameter 'b' leaks // known-fp: owned parameter 'b' leaks

// (b) freeing a list by walking the parameter
static void list_free(struct node *own l) {
  while (l) {
    struct node *own next = l->next;
    free(l->name);
    free(l);
    l = next;
  }
} // reported: owned parameter 'l' leaks // known-fp: owned parameter 'l' leaks

// the same, accepted
static void sb_free_ok(struct sb *own b) {
  if (b) {
    free(b->data);
    free(b);
  }
  return;
}

int main(void) {
  struct sb *own b = malloc(sizeof *b);
  if (!b)
    return 1;
  b->data = strdup("x");
  sb_free(b);
  sb_free_ok(NULL);
  struct node *own n = malloc(sizeof *n);
  if (!n)
    return 1;
  n->name = strdup("n");
  n->next = NULL;
  list_free(n);
  return 0;
}
