#include <stdlib.h>
#include <string.h>
#include "lendle.h"
#pragma lendle checked

struct two { int a, b; };

int disjoint_fields(void) {
  struct two s = {1, 2};
  int *mut(_) m = &s.a;
  s.b = 3;                     // different field: fine
  *m = 4;
  return s.a + s.b;
}

int same_field(void) {
  struct two s = {1, 2};
  int *mut(_) m = &s.a;
  int y = s.a;                 // expect-error: cannot use 's.a' because it is mutably borrowed
  *m = 4;
  return y;
}

int whole_vs_field(void) {
  struct two s = {1, 2};
  const int *ref(_) r = &s.b;
  s = (struct two){0, 0};      // expect-error: cannot assign to 's' because it is borrowed
  return *r;
}

void sink(char *own p) { free(p); }

int moved_in_condition(void) {
  char *own p = malloc(1);
  sink(p);
  if (p)                       // expect-error: use of moved value 'p'
    return 1;
  return 0;
}

lifetimes(a) char *mut(a) first_mut(char *mut(a) s) { return s; }

void mut_chain(void) {
  char *own buf = malloc(4);
  if (!buf) return;
  char *mut(_) m = first_mut(buf);
  const char *ref(_) r = buf;  // expect-error: cannot borrow '*buf' as shared because it is also borrowed as mutable
  m[0] = 'x';
  (void)r;
  free(buf);
}

void mut_chain_ok(void) {
  char *own buf = malloc(4);
  if (!buf) return;
  char *mut(_) m = first_mut(buf);
  m[0] = 'x';
  const char *ref(_) r = buf;  // m is dead: fine
  (void)strlen(r);
  free(buf);
}

char *own give(void) {
  char *own p = malloc(1);
  return p;
}

void take_result(void) {
  char *own p = give();
  (void)strlen(give());        // expect-error: owned pointer returned by 'give' is only borrowed
  free(p);
}
