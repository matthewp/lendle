// h52 HOLE: `unsafe` in front of a function whose body comes from a macro
// also switches off checking for the functions after it. lendle finds what
// an `unsafe` marks from the raw source text: a function is unsafe when the
// closest `unsafe` before its name has no `;`, `{` or `}` between the two.
// A macro-generated definition has none of those in the text, so every
// function up to the next literal brace or semicolon qualifies, including
// the hand-written one whose own `{` comes after its name. No warning.
// Rust: `unsafe fn` marks one item; there is no way for it to leak onto
// the next.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

struct item {
  char *own name;
};

// generated accessors, X-macro style
#define DEFINE_RESET(T, field) void T##_reset(struct T *p) { free(p->field); p->field = NULL; }

unsafe DEFINE_RESET(item, name) // trusted: generated code

// everything from here to the first literal brace is unchecked too
void item_free(struct item *own it) {
  free(it->name);
  free(it);
  free(it->name); // use after free and double free // expect-error: use of 'it' after it was freed
}

// checked again (a `}` came before its name)
void item_free2(struct item *own it) {
  free(it->name);
  free(it);
  free(it->name); // expect-error: use of 'it' after it was freed
}

int main(void) {
  struct item *own it = malloc(sizeof *it);
  if (!it)
    return 1;
  it->name = strdup("x");
  item_free(it);
  return 0;
}
