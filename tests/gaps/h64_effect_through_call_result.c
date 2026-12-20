// h64 FIXED (fail closed): an owner read through a call's result, a store
// through one, and an effect on what one points to are errors
// ([untracked-place], [untracked-effect]). What follows a refused line is
// a follow-on, not a gap.
//
// (as found:)
// h64 HOLE: an owner reached through a call's result. `free(*slot(v))`,
// `sb_free(buf_of(c))` (a `drop` parameter) and `sb_reset(buf_of(c))`
// (`clear`) act on memory the accessor's argument owns, but the effect is
// recorded nowhere: the struct behind the accessor still counts as holding
// its owners. A second free through the accessor, a free through the plain
// path afterwards, and returning with the caller's struct emptied are all
// accepted. h53 fixed *stores* through a returned slot (`*slot(p) = x`);
// frees, moves and the drop / clear / uninit effects were left out.
// Rust: fn buf_of(c: &mut Conn) -> &mut Sb; `drop(*buf_of(c))` is E0507
// (cannot move out of a mutable reference), and a destructor taking the
// value can't be given a borrow.
// Matrix: `escape_local__returned_slot` and `lifetime_mismatch__returned_slot`
// have the "returned slot" context for stores only. Missing: the same
// column for the ownership rows (use after free, double free, move, leak)
// and the caller-effect rows (drop, clear, uninit, on_ok).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

struct sb {
  char *own data;
  size_t len;
};
struct conn {
  struct sb in;
  char *own host;
};
void sb_init(struct sb *uninit b, const char *s);
void sb_free(struct sb *drop b);
void conn_init(struct conn *uninit c, const char *host);
void conn_close(struct conn *drop c);

// accessors: a borrow of part of the argument (elided lifetimes)
struct sb *buf_of(struct conn *c) { return &c->in; }
char *own *host_slot(struct conn *c) { return &c->host; }

// (a) a destructor on the accessor's result, then on the struct itself
static void drop_twice(void) {
  struct conn c;
  conn_init(&c, "a.example");
  sb_free(buf_of(&c)); // frees c.in.data // expect-error: lendle can't tell what this argument (a call's result) points to, so it can't apply 'drop' to it
  conn_close(&c);      // frees it again (follow-on: the call above is refused)
}

// (b) a free through a returned slot, twice
static void free_twice(struct conn *c) {
  free(*host_slot(c)); // expect-error: lendle can't track the owned pointer read through a call's result, so it can't free it
  free(*host_slot(c)); // double free // expect-error: lendle can't track the owned pointer read through a call's result, so it can't free it
  *host_slot(c) = NULL; // expect-error: lendle can't track the owner this assigns to (reached through a call's result), so it can't tell what it overwrites
}

// (c) the caller's struct is left with a freed field, and nothing is said
static void drop_and_leave(struct conn *c) {
  sb_free(buf_of(c)); // expect-error: lendle can't tell what this argument (a call's result) points to, so it can't apply 'drop' to it
} // (follow-on: the call above is refused)

// (d) use after the free
static void use_after(void) {
  struct conn c;
  conn_init(&c, "d.example");
  free(*host_slot(&c)); // expect-error: lendle can't track the owned pointer read through a call's result, so it can't free it
  puts(c.host); // use after free (follow-on: the free above is refused)
  c.host = NULL; // (follow-on of the refused free) // known-fp: assigning to 'c.host' leaks the owned pointer it held
  conn_close(&c);
}

int main(int argc, char **argv) {
  (void)argv;
  struct conn c;
  conn_init(&c, "main.example");
  switch (argc) {
  case 1: drop_twice(); break;
  case 2: free_twice(&c); break;
  case 3: drop_and_leave(&c); break;
  default: use_after(); break;
  }
  conn_close(&c); // after drop_and_leave: double free
  return 0;
}

void sb_init(struct sb *uninit b, const char *s) {
  b->data = strdup(s);
  b->len = strlen(s);
}
void sb_free(struct sb *drop b) { free(b->data); }
void conn_init(struct conn *uninit c, const char *host) {
  sb_init(&c->in, "");
  c->host = strdup(host);
}
void conn_close(struct conn *drop c) {
  sb_free(&c->in);
  free(c->host);
}
