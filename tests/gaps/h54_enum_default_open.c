// h54 HOLE: in a switch over a status, an enum `default` that leaves one
// enumerator uncovered is taken to be exactly that enumerator ("like a Rust
// match"). C enums aren't closed: the callee may return any integer, and a
// value that isn't an enumerator is classified as a failure in the callee
// (so `*out` may stay unset) and as the success case in the caller.
// Rust: enums are closed; a foreign code has to be converted first.
// FIXED (restructure): the closed enum is part of the contract, so the
// body may only return enumerators.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

enum code { OK, E_NOMEM, E_MISSING };

static int backend_lookup(const char *key) { return key[0] == '?' ? 7 : 0; } // its own error space

ok_if(OK) enum code lookup(const char *key, char *own *uninit on_ok out) {
  int rc = backend_lookup(key);
  if (rc)
    return (enum code)7; // expect-error: 'lookup' returns a value converted to 'enum code' that isn't one of its enumerators
  *out = strdup(key);
  if (!*out)
    return E_NOMEM;
  return OK;
}

void show(const char *key) {
  char *own v;
  switch (lookup(key, &v)) {
  case E_NOMEM:
  case E_MISSING:
    return;
  default: // "must be OK"
    puts(v); // uninitialized when lookup returned 7 (now rejected in lookup)
    free(v);
  }
}

int main(void) {
  show("?");
  return 0;
}
