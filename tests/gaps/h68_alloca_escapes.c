// h68 FIXED: alloca memory is a borrow of a hidden local of the frame,
// so it can't escape the function.
//
// (as found:)
// h68 HOLE: memory from `alloca` (and so glibc's `strdupa` / `strndupa`,
// which expand to `__builtin_alloca`) is not a local. It is the result of
// a trusted function with no pointer argument, so it borrows nothing: it
// can be returned, stored in the caller's struct or in a `ref(static)`
// place, and it is gone when the function returns. An array, a VLA
// (`char buf[n]`) and a compound literal in the same positions are all
// caught ("returning a reference to local variable").
// ASan sees only (b): a fixed-size alloca is an ordinary stack slot, a
// variable-size one isn't in its use-after-return model. Built plainly,
// (a) and (c) print the bytes smash() wrote over the dead frame.
// Rust: there is no alloca; the twin is a local buffer, and returning a
// borrow of it is E0515, storing one in the caller's struct E0597.
// Matrix: the escape rows (`escape_local__*`) use one kind of stack
// memory, a named local array. Missing column: where the stack memory
// comes from (named local, VLA, compound literal [h18], alloca / strdupa,
// a by-value parameter).
#include <alloca.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

// (not a bounds test: its indexing and pointer arithmetic go unchecked)
#pragma lendle no_bounds

struct lifetimes(a) token {
  const char *ref(a) text;
};

// (a) returned under the argument's lifetime
static const char *upper(const char *s) {
  size_t n = strlen(s);
  char *p = alloca(n + 1);
  for (size_t i = 0; i <= n; i++)
    p[i] = (char)(s[i] >= 'a' && s[i] <= 'z' ? s[i] - 32 : s[i]);
  return p; // expect-error: returning a reference to local
}

// (b) returned as 'static
static const char *ref(static) banner(void) {
  char *p = alloca(16);
  strcpy(p, "lendle");
  return p; // expect-error: returning a reference to local variable 'alloca memory'
}

// (c) stored where the caller can see it
static void first_word(struct token *t, const char *s) {
  size_t n = strcspn(s, " ");
  char *w = __builtin_alloca(n + 1);
  memcpy(w, s, n);
  w[n] = 0;
  t->text = w; // expect-error: storing a reference to local
}

static void smash(void) { // reuse the dead frames
  volatile char pad[256];
  memset((char *)pad, 'X', sizeof pad);
}

int main(int argc, char **argv) {
  (void)argv;
  const char *r;
  struct token t = {""};
  switch (argc) {
  case 1: r = upper("returned"); break;
  case 2: r = banner(); break;
  default:
    first_word(&t, "stored where");
    r = t.text;
    break;
  }
  smash();
  puts(r); // reads a dead stack frame
  return 0;
}
