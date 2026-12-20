// d03 BY DESIGN (README, "Redeclarations": an annotated redeclaration of a
// libc function is the user's signature and replaces the built-in table
// entry). Worth knowing how little it takes: an annotation that only
// *restates a default* (`const char *ref(_) s` is what an unannotated
// `const char *` parameter means anyway) makes the declaration "annotated",
// and the whole built-in model goes: here strtol's endptr no longer borrows
// the string (an unannotated `char **` gets a lifetime of its own), so the
// c13 fix is undone for every strtol call in the file, with no diagnostic.
// The same line for strdup makes its result a borrow of `s` (a silent
// leak). A warning when a redeclaration drops a table entry's out-parameter
// or ownership model would make this visible.
// Rust: there is one signature per function.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

long strtol(const char *ref(_) s, char **end, int base); // "just documenting that s is only read"

long parse_first(const char *text, const char **rest_out) {
  char *own copy = strdup(text);
  if (!copy)
    return 0;
  char *end = NULL;
  long v = strtol(copy, &end, 10);
  free(copy); // known-gap: cannot free 'copy' because it is borrowed
  *rest_out = "";
  puts(end); // use after free
  return v;
}

int main(void) {
  const char *rest;
  printf("%ld\n", parse_first("12 apples", &rest));
  return 0;
}
