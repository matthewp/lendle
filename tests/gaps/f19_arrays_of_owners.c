// f19 FALSE POSITIVE (in a listed limitation): arrays of owners. The
// README says they "aren't tracked per element" (k05: leaks go unseen).
// What it doesn't say is that correct code using one is rejected at almost
// every line: the array as a whole has an ownership state that no element
// store changes, so
//   * a store into an element is "use of uninitialized owned pointer 't'"
//     (the first one), then "assigning to 't[]' leaks the owned pointer it
//     held" (every later one);
//   * a read or free of an element is "use of uninitialized owned pointer";
//   * with calloc'd storage, the second free is a "double free of
//     'v->items[]'" and the struct "leaks 'v->items'".
// This holds for a local `char *own t[2]` (with or without an
// initializer), an array field, and a flexible array member. The only way
// to hold several owners in checked code is one named variable or field
// each, or an unannotated `char **` (untracked, k05).
// Rust: [Option<String>; 2] and Vec<String> are accepted.
// Matrix: `use_after_free__element` is the one ownership cell for elements
// (a known gap). Missing: the *ok* halves for elements: init, read,
// free, loop over, for a local array, an array field, a flexible array
// member and an initializer list. They would be known-fp today.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

struct argv2 {
  size_t n;
  char *own items[2];
};
struct vec {
  size_t n;
  char *own items[]; // flexible array member
};

static void local_array(void) {
  char *own t[2];
  t[0] = strdup("a"); // known-fp: use of uninitialized owned pointer 't'
  t[1] = strdup("b"); // known-fp: use of uninitialized owned pointer 't' // known-fp: assigning to 't[]' leaks the owned pointer it held
  free(t[0]); // known-fp: use of uninitialized owned pointer 't'
  free(t[1]); // known-fp: use of uninitialized owned pointer 't'
}

static void initializer(void) {
  char *own t[2] = {strdup("a"), strdup("b")};
  free(t[0]); // known-fp: use of uninitialized owned pointer 't'
  free(t[1]); // known-fp: use of uninitialized owned pointer 't'
}

static void array_field(void) {
  struct argv2 *own v = calloc(1, sizeof *v);
  if (!v)
    return;
  v->items[0] = strdup("a"); // known-fp: assigning to 'v->items[]' leaks the owned pointer it held
  v->items[1] = strdup("b"); // known-fp: assigning to 'v->items[]' leaks the owned pointer it held
  free(v->items[0]);
  free(v->items[1]); // known-fp: double free of 'v->items[]'
  free(v); // known-fp: freeing 'v' leaks 'v->items', which it owns
}

static void flexible(size_t n) {
  struct vec *own v = calloc(1, sizeof *v + n * sizeof(char *));
  if (!v)
    return;
  v->n = n;
  for (size_t i = 0; i < n; i++)
    v->items[i] = strdup("x"); // known-fp: assigning to 'v->items[]' leaks the owned pointer it held
  for (size_t i = 0; i < n; i++)
    free(v->items[i]); // known-fp: double free of 'v->items[]'
  free(v); // known-fp: freeing 'v' leaks 'v->items', which it owns
}

int main(void) {
  local_array();
  initializer();
  array_field();
  flexible(3);
  return 0;
}
