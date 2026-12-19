// Arguments of one call: an owner moved by one argument can't be used by
// another; scanf writes through its variadic pointers. Freeing a struct
// checks the owned fields of structs nested in it.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

void sink2(char *own a, char *own b);
void sink_read(char *own a, const char *b);
void read_sink(const char *b, char *own a);

void moved_twice(void) {
  char *p = strdup("x");
  sink2(p, p); // expect-error: use of moved value 'p'
}

void moved_then_lent(void) {
  char *p = strdup("x");
  sink_read(p, p); // expect-error: use of moved value 'p'
}

// two different owners: fine
void two(void) {
  char *p = strdup("x"), *q = strdup("y");
  sink2(p, q);
}

// lent to the call, then moved by it
void lent_then_moved(void) {
  char *p = strdup("x");
  read_sink(p, p); // expect-error: cannot move out of 'p' because it is borrowed
}

void scan_while_shared(void) {
  char buf[8] = "abc";
  const char *view = buf;
  if (scanf("%7s", buf) == 1) // expect-error: cannot borrow 'buf' as mutable because it is also borrowed as shared
    puts(view);
}

void scan_ok(void) {
  char buf[8];
  int n;
  if (sscanf("12 ab", "%d %7s", &n, buf) == 2)
    printf("%d %s\n", n, buf);
}

struct box {
  char *own data;
};
struct pair {
  struct box a;
  struct box b;
};

void drop_shallow(struct pair *own p) {
  free(p->a.data);
  free(p); // expect-error: freeing 'p' leaks 'p->b.data', which it owns
}

void drop_deep(struct pair *own p) {
  free(p->a.data);
  free(p->b.data);
  free(p);
}

// a borrow carried inside an argument conflicts like a direct one
struct lifetimes(a) view {
  const char *ref(a) p;
  size_t n;
};
struct view view_of(const struct box *b) { return (struct view){b->data, 1}; }
void box_append(struct box *b, struct view v);
void box_append_p(struct box *b, const struct view *v);

void append_self(struct box *b) {
  struct view v = view_of(b);
  box_append(b, v); // expect-error: cannot borrow '*b' as mutable because another argument of the same call borrows it
}

void append_self_p(struct box *b) {
  struct view v = view_of(b);
  box_append_p(b, &v); // expect-error: cannot borrow '*b' as mutable because another argument of the same call borrows it
}

void append_other(struct box *b, const struct box *c) {
  struct view v = view_of(c);
  box_append(b, v);
}
