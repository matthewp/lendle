// f20 FIXED: a statement expression's value is its last expression; an
// owned local yielded by it moves out.
//
// (as found:)
// f20 FALSE POSITIVE: the value of a GNU statement expression. h41 made
// moves and borrows *through* `({ ...; p; })` visible when p is declared
// outside it. A local declared inside the statement expression and
// yielded as its value is reported as leaking at the closing `}`: the
// value isn't seen as a move out of the block. That is how every "take"
// macro is written (GLib's g_steal_pointer, the kernel's no_free_ptr,
// systemd's TAKE_PTR):
//   #define TAKE_PTR(p) ({ typeof(p) t_ = (p); (p) = NULL; t_; })
// Rust: a block's tail expression moves out of the block:
// `let s = { let t = v.take(); t };` is accepted (mem::take is the
// function form).
// Matrix: no statement-expression column. Missing: a value produced by
// `({ ... })` (also `?:` with two operands, comma) as the source of a
// move, in the ownership rows.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

struct sb {
  char *own data;
  size_t len;
};

#define TAKE_PTR(p) ({ typeof(p) t_ = (p); (p) = NULL; t_; })

// hands the buffer to the caller and leaves the struct empty
static char *own sb_take(struct sb *b) {
  b->len = 0;
  return TAKE_PTR(b->data);
}

static void local(void) {
  char *own p = strdup("local");
  char *own q = ({ char *own t = p; t; });
  free(q);
}

int main(void) {
  struct sb b = {strdup("taken"), 5};
  char *own s = sb_take(&b);
  if (s)
    puts(s);
  free(s);
  free(b.data); // NULL after the take
  local();
  return 0;
}
