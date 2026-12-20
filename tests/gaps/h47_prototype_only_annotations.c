// h47 HOLE: annotations written only on the prototype (the usual place: the
// header) are what callers are checked against, but the body of a
// definition that doesn't repeat them is checked as if the parameters were
// plain. `own` and ref(..)/mut(..) do carry over (the signature comes from
// the annotated declaration), but uninit, drop, clear, `T *own *uninit` and
// on_ok/on_err are read from the definition's own parameter types, so the
// "must fill / must release / must set / only on success" checks never run.
// No "this declaration doesn't have the annotations of its definition"
// error either: that check needs an annotated definition.
// Rust: the signature is written once; a body that doesn't initialise an
// out value or that drops a value it only borrowed doesn't compile.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "h47_prototype_only_annotations.h"

void sb_init(struct sb *b) { b->len = 0; } // expect-error: 'b->s' is not initialized before returning, but 'b' is an uninit parameter

void sb_free(struct sb *b) { b->len = 0; } // expect-error: 'b->s' still holds an owned pointer when the function returns, but 'b' is a drop parameter

void sb_reset(struct sb *b) { b->len = 0; } // expect-error: 'b->s' still holds an owned pointer when the function returns, but 'b' is a clear parameter

int sb_dup(const struct sb *b, char **out) {
  if (!b->s)
    return -1; // expect-error: '*out' is not initialized before returning, but 'out' is an uninit parameter
  *out = strdup(b->s);
  return 0;
}

bool sb_adopt(struct sb *b, char *s) {
  if (b->s) {
    free(s);
    return false; // expect-error: owned parameter 's' is moved or freed, but the caller keeps it on a return that fails
  }
  b->len = strlen(s);
  b->s = s;
  return true;
}

int main(int argc, char **argv) {
  (void)argv;
  struct sb b;
  if (argc == 1) {
    sb_init(&b); // b.s is still garbage
    free(b.s);   // free of an uninitialized pointer
  } else if (argc == 2) {
    b.s = NULL;
    b.len = 0;
    char *own copy;
    sb_dup(&b, &copy);
    free(copy); // free of an uninitialized pointer
  } else if (argc == 3) {
    b.s = strdup("old");
    b.len = 3;
    char *own s = strdup("new");
    if (s && !sb_adopt(&b, s))
      free(s); // double free
    sb_free(&b); // leaks "old": lendle takes b.s as released
  } else {
    b.s = strdup("x");
    b.len = 1;
    sb_reset(&b); // leaks: lendle takes b.s as NULL now
  }
  return 0;
}
