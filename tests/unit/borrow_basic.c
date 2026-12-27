#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include "lendle.h"

// (not a bounds test: its indexing and pointer arithmetic go unchecked)
#pragma lendle no_bounds

size_t len(const char *ref(_) s) { return strlen(s); }
void fill(char *mut(_) s, char c) { s[0] = c; }
lifetimes(a) const char *ref(a) skip(const char *ref(a) s) { return s + 1; }

// NLL: the borrow ends at its last use, so mutation afterwards is fine.
int nll_ok(void) {
  int x = 1;
  const int *ref(_) r = &x;
  int y = *r;
  x = 2;
  return x + y;
}

int write_while_shared(void) {
  int x = 1;
  const int *ref(_) r = &x;
  x = 2;                       // expect-error: cannot assign to 'x' because it is borrowed
  return *r;
}

int read_while_mut(void) {
  int x = 1;
  int *mut(_) m = &x;
  int y = x;                   // expect-error: cannot use 'x' because it is mutably borrowed
  *m = 3;
  return y;
}

int two_muts(void) {
  int x = 1;
  int *mut(_) a = &x;
  int *mut(_) b = &x;          // expect-error: cannot borrow 'x' as mutable more than once
  *a = 1;
  *b = 2;
  return x;
}

void free_while_borrowed(void) {
  char *own buf = malloc(8);
  if (!buf) return;
  buf[0] = 0;
  const char *ref(_) s = skip(buf);
  free(buf);                   // expect-error: cannot free 'buf' because it is borrowed
  printf("%zu\n", len(s));
}

void fill_while_shared(void) {
  char *own buf = malloc(8);
  if (!buf) return;
  const char *ref(_) s = buf;
  fill(buf, 'x');              // expect-error: cannot borrow '*buf' as mutable because it is also borrowed as shared
  printf("%s\n", s);
  free(buf);
}

void fill_ok(void) {
  char *own buf = malloc(8);
  if (!buf) return;
  fill(buf, 'x');
  const char *ref(_) s = buf;
  printf("%zu\n", len(s));
  fill(buf, 'y');
  free(buf);
}

const int *ref(static) dangling(void) {
  int x = 3;
  return &x;                   // expect-error: returning a reference to local variable 'x'
}

lifetimes(a, b) const char *ref(a) wrong_lt(const char *ref(a) s, const char *ref(b) t) {
  return t;                    // expect-error: returned borrow has lifetime 'b' but the signature promises 'a'
}

int scope_end(void) {
  const int *ref(_) r = 0;
  {
    int x = 5;
    r = &x;
  }                            // expect-error: 'x' does not live long enough
  return *r;
}

void loop_ok(void) {
  char *own buf = malloc(16);
  if (!buf) return;
  for (int i = 0; i < 3; i++) {
    fill(buf, 'a');
    const char *ref(_) s = skip(buf);
    (void)len(s);
  }
  free(buf);
}

void same_call(void) {
  char *own buf = malloc(16);
  if (!buf) return;
  buf[0] = 0;
  strcpy(buf, buf);            // expect-error: cannot borrow '*buf' as mutable because another argument
  free(buf);
}

void through_ref(const char *ref(_) s, char *ref(_) t) {
  t[0] = 'x';                  // expect-error: cannot assign through shared reference
  (void)s;
}

void mut_from_ref(const char *ref(_) s) {
  char *mut(_) m = (char *)s;  // expect-error: cannot borrow 's' as mutable: it is a shared reference
  (void)m;
}

// an unannotated local borrows from its initializer (was: an error asking
// for an annotation)
int no_ann(void) {
  int x = 0;
  int *p = &x;
  x = 1;                       // expect-error: cannot assign to 'x' because it is borrowed
  return *p;
}

const char *ref(_) two_inputs(const char *ref(_) a, const char *ref(_) b); // expect-error: cannot infer the lifetime
const int *ref(_) no_inputs(void);  // expect-error: cannot infer the lifetime

// elision: one input lifetime flows to an '_' output
const char *ref(_) trim(const char *ref(_) s) {
  while (*s == ' ')
    s++;
  return s;
}

void sink(char *own p) { free(p); }
void move_while_borrowed(void) {
  char *own buf = malloc(8);
  if (!buf) return;
  buf[0] = 0;
  const char *ref(_) t = trim(buf);
  sink(buf);                   // expect-error: cannot move out of 'buf' because it is borrowed
  printf("%s\n", t);
}

void elided_result_borrows(void) {
  char *own buf = malloc(8);
  if (!buf) return;
  buf[0] = 0;
  const char *ref(_) t = trim(buf);
  buf[0] = 'x';                // expect-error: cannot assign to '*buf' because it is borrowed
  printf("%s\n", t);
  free(buf);
}
