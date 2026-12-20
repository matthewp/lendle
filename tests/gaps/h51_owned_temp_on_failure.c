// h51 HOLE (leak): an owned temporary passed for a parameter that is taken
// only on success (`T *own on_ok`, or realloc's block). When the call
// fails nobody owns the temporary: it has no name, so the caller can't
// free it, and lendle reports nothing. With a variable the same code is an
// error ("owned parameter leaks" / "'p' leaks") until the failure path
// frees it. Discarding an owned call result is otherwise a leak in lendle
// (`malloc(10);`), so this is a missed case of its own rule.
// Rust can't leak here (Err(v) is dropped), so the twin compiles: the bug
// is expressible only because C has no drop.
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

struct list {
  char *own item;
};

// takes s only on success
ok_if(true) bool list_add(struct list *l, char *own on_ok s) {
  if (l->item)
    return false; // full: s is still the caller's
  l->item = s;
  return true;
}

void add_copy(struct list *l, const char *s) {
  if (!list_add(l, strdup(s))) // expect-error: leaks the owned pointer returned by 'strdup'
    fprintf(stderr, "list full\n");
}

// the same through a variable is caught
void add_copy_var(struct list *l, const char *s) {
  char *own d = strdup(s);
  if (!list_add(l, d))
    fprintf(stderr, "list full\n");
} // expect-error: 'd' may leak

char *own grow_copy(const char *s) {
  char *own q = realloc(strdup(s), (size_t)-1 / 2); // fails; the copy leaks // expect-error: leaks the owned pointer returned by 'strdup'
  return q;
}

int main(int argc, char **argv) {
  (void)argv;
  struct list l = {NULL};
  if (argc == 1) {
    add_copy(&l, "one");
    add_copy(&l, "two"); // leaks the copy of "two"
  } else if (argc == 2) {
    free(grow_copy("three"));
  } else {
    add_copy_var(&l, "four");
  }
  free(l.item);
  return 0;
}
