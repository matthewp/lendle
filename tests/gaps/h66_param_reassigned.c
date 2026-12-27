// h66 FIXED (fail closed): a parameter with an exit obligation (uninit,
// drop, clear, an out-parameter) that the body assigns, steps or adds to
// is an error where it happens ([repointed-param]): the contract is about
// the caller's object, which lendle can't follow once the variable points
// elsewhere. Use another variable for the new target.
//
// h66 HOLE (as found; body vs. contract): the exit obligations of `uninit`, `drop`,
// `clear` and `T *own *uninit` are checked against whatever the parameter
// *variable* points to at the return, not against the caller's object it
// pointed to on entry. A body that re-points the parameter (`if (!out) out
// = &dummy;` written without the test, `x = other;`, `x++`) and then does
// the work on the new target satisfies the check, and the caller's object
// is never initialized, released or cleared. Callers rely on the contract.
// Rust: an init function returns the value (`fn init() -> Sb`), so every
// path must produce it: E0308 otherwise; `let b: Sb; ...; use(b)` without
// it is E0381. For clear, `fn clear(x: &mut Sb)` re-pointed at a local
// simply doesn't touch the caller's value, but the caller's value is then
// still valid and owned, which is exactly what `clear`/`drop` deny here.
// Matrix: the contract rows (contract_uninit, _drop, _clear, _out, with
// on_ok / on_err) come in two columns, definition and prototype. Missing
// column: the body assigns the parameter variable (`x = &local`, `x =
// other parameter`, `x++`, under a condition).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

// (not a bounds test: its indexing and pointer arithmetic go unchecked)
#pragma lendle no_bounds

struct sb {
  char *own data;
  size_t len;
};

// (a) an init function that fills a local instead
void sb_init(struct sb *uninit b, const char *s) {
  struct sb tmp;
  b = &tmp; // (a slip for `*b = tmp` at the end) // expect-error: 'b' has a contract
  b->data = strdup(s);
  b->len = strlen(s);
  free(tmp.data);
}

// (b) an out-parameter re-pointed at a dummy
void get_name(char *own *uninit out, int quiet) {
  char *own dummy = NULL;
  if (quiet)
    out = &dummy; // "the caller doesn't want it" // expect-error: 'out' has a contract
  *out = strdup("name");
  free(dummy);
}

// (c) a reset function that clears another struct
void sb_reset_into(struct sb *clear b, struct sb *spare) {
  b = spare; // expect-error: 'b' has a contract
  free(b->data);
  b->data = NULL;
}

// (d) an init function that steps past the element it was given
void sb_init_next(struct sb *uninit v) {
  v++; // expect-error: 'v' has a contract
  v->data = NULL;
  v->len = 0;
}

// callers: all of this is accepted, on the strength of the contracts
static void use_uninit(void) {
  struct sb b;
  sb_init(&b, "a");
  puts(b.data); // reads an uninitialized pointer
  free(b.data);
}
static void use_out(void) {
  char *own name;
  get_name(&name, 1);
  puts(name); // reads an uninitialized pointer
  free(name);
}
static void use_clear(void) {
  struct sb b = {strdup("c"), 1};
  struct sb spare = {NULL, 0};
  sb_reset_into(&b, &spare);
  free(spare.data);
} // b.data leaks: it is "NULL after clear"
static void use_all(void) {
  struct sb v[2];
  sb_init_next(v);
  free(v[0].data); // frees an uninitialized pointer
}

int main(int argc, char **argv) {
  (void)argv;
  switch (argc) {
  case 1: use_uninit(); break;
  case 2: use_out(); break;
  case 3: use_clear(); break;
  default: use_all(); break;
  }
  return 0;
}
