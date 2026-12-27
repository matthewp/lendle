// Fields and elements reached through a call result keep the borrow the
// result carries: get(x)->f, &get(x)->f, &f(x)[i].
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

// (not a bounds test: its indexing and pointer arithmetic go unchecked)
#pragma lendle no_bounds

struct item {
  char *own name;
  int count;
};
struct table {
  struct item items[2];
};

struct item *at(struct table *t, int i) { return &t->items[i]; }
const struct item *peek(const struct table *t, int i) { return &t->items[i]; }
void table_drop(struct table *own t); // frees the names too

void count_ptr(struct table *own t) {
  int *c = &at(t, 0)->count;
  table_drop(t); // expect-error: cannot move out of 't' because it is borrowed
  *c = 1;
}

void name_ptr(struct table *own t) {
  const char *s = peek(t, 0)->name;
  table_drop(t); // expect-error: cannot move out of 't' because it is borrowed
  puts(s);
}

// a mut borrow through a call result conflicts with a shared one
void conflict(struct table *t) {
  const struct item *a = peek(t, 0);
  at(t, 1)->count = 2; // expect-error: cannot borrow '*t' as mutable because it is also borrowed as shared
  printf("%d\n", a->count);
}

// used before the owner goes away: fine
void used_first(struct table *own t) {
  int *c = &at(t, 0)->count;
  *c += 1;
  const char *s = peek(t, 1)->name;
  puts(s);
  table_drop(t);
}

// scalars and copies carry no borrow
void scalars(struct table *own t) {
  int n = at(t, 0)->count;
  char *copy = strdup(peek(t, 0)->name);
  table_drop(t);
  printf("%d %s\n", n, copy);
  free(copy);
}

char *skip(char *s) { return s + 1; }
void element(void) {
  char *buf = strdup("hello");
  if (!buf)
    return;
  char *c = &skip(buf)[1];
  *c = 'x';
  free(buf);
}
