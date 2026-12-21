// Struct values with owned fields move, as in Rust (a struct holding a Box
// is not Copy): copying, passing or returning one moves its owned fields,
// and a struct returned by a call holds values that must be freed.
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

struct str {
  char *own p;
  size_t n;
};
struct pair {
  struct str a, b;
};

struct str str_new(const char *s) { return (struct str){strdup(s), strlen(s)}; }
void str_drop(struct str s) { free(s.p); }
size_t str_len(const struct str *s) { return s->n; }

// returning a local moves it out: nothing leaks
struct str local_returned(const char *s) {
  struct str r = {strdup(s), strlen(s)};
  return r;
}

void result_freed(void) {
  struct str a = str_new("x");
  free(a.p);
}

void result_passed_on(void) {
  struct str a = str_new("x");
  str_drop(a);
  str_drop(str_new("y"));
}

void copy_then_use_copy(void) {
  struct str a = str_new("x");
  struct str b = a;
  free(b.p);
}

void reassign_after_move(void) {
  struct str a = str_new("x");
  str_drop(a);
  a = str_new("y");
  free(a.p);
}

void null_literal(void) {
  struct str a = str_new("x");
  free(a.p);
  a = (struct str){NULL, 0};
}

void borrowed_not_moved(void) {
  struct str a = str_new("x");
  size_t n = str_len(&a);
  (void)n;
  free(a.p);
}

void nested(void) {
  struct pair p = {str_new("a"), str_new("b")};
  struct pair q = p;
  free(q.a.p);
  free(q.b.p);
}

void nested_leak(void) {
  struct pair p = {str_new("a"), str_new("b")};
  free(p.a.p);
} // expect-error: 'p.b.p' leaks

void discarded(void) {
  str_new("x"); // expect-error: owned pointer returned by 'str_new' is discarded (leak)
}

void param_leaks(struct str s) {
  (void)s.n;
} // expect-error: owned parameter 's.p' leaks

void param_moved_on(struct str s) { str_drop(s); }

void use_after_copy(void) {
  struct str a = str_new("x");
  struct str b = a;
  free(b.p);
  free(a.p); // expect-error: use of moved value 'a.p'
}

void copy_out_of_shared(const struct str *s) {
  struct str mine = *s; // a bitwise copy: mine.p is s->p, not an owner (f25)
  free(mine.p); // expect-error: use of uninitialized owned pointer 'mine.p'
}

struct str pick(int c, struct str x, struct str y) {
  if (c) {
    str_drop(y);
    return x;
  }
  str_drop(x);
  return y;
}
