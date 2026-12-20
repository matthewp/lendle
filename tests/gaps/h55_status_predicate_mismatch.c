// h55 HOLE: the header/definition mismatch check compares parameter and
// result annotations, not ok_if / ok_unless. The header says `ok_if(0)`;
// the definition (h55_status_predicate_mismatch_impl.c) says
// `ok_unless(0)`. In the definition's file, clang keeps both attributes on
// the definition and lendle lets the later kind win, so the body (and any
// caller in that file) is checked against ok_unless(0), with no mismatch
// error. This file sees only the header, so it is checked against
// ok_if(0): success and failure are swapped between the two sides and both
// files pass. (ok_if(0) vs ok_if(1) fails closed: the first attribute wins
// everywhere and the body gets an error.)
// Rust: the Result type is the signature; there is nothing to disagree.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "h55_status_predicate_mismatch.h"

void show(const char *key) {
  char *own v;
  if (cfg_get(key, &v) != 0)
    return; // really: found, and v leaks
  puts(v); // really: not found, v is uninitialized
  free(v);
}

int main(int argc, char **argv) {
  (void)argv;
  show(argc == 1 ? "shell" : "home");
  return 0;
}
