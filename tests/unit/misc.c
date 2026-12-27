#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

// (not a bounds test: its indexing and pointer arithmetic go unchecked)
#pragma lendle no_bounds

void fill(char *mut(_) s, char c) { s[0] = c; }

// goto-based cleanup: the classic C pattern
int cleanup(void) {
  int rc = 1;
  char *own a = malloc(8);
  if (!a)
    goto out;
  char *own b = malloc(8);
  if (!b)
    goto free_a;
  fill(a, 'a');
  fill(b, 'b');
  rc = 0;
  free(b);
free_a:
  free(a);
out:
  return rc;
}

int cleanup_bug(void) {
  char *own a = malloc(8);
  if (!a)
    goto out;
  char *own b = malloc(8);
  if (!b)
    goto out;
  free(b);
  free(a);
out:
  return 0;            // expect-error: 'a' may leak
}

// reborrowing a mut borrow
int reborrow_ok(void) {
  int x = 0;
  int *mut(_) a = &x;
  int *mut(_) b = a;
  *b = 1;
  *a = 2;
  return x;
}

int reborrow_bad(void) {
  int x = 0;
  int *mut(_) a = &x;
  int *mut(_) b = a;
  *a = 2;              // expect-error: cannot assign to '*a' because it is borrowed
  *b = 1;
  return x;
}

void pass_mut_twice(char *mut(_) m) {
  fill(m, 'a');
  fill(m, 'b');
}

// a borrow through a chain: c borrows b which borrows the buffer
void chain(void) {
  char *own buf = malloc(4);
  if (!buf) return;
  buf[0] = 0;
  const char *ref(_) b = buf;
  const char *ref(_) c = b + 1;
  free(buf);           // expect-error: cannot free 'buf' because it is borrowed
  printf("%s\n", c);
}

// own pointer stored in a local struct value
struct pair { char *own first; char *own second; };
void struct_field_leak(void) {
  struct pair p = {NULL, NULL};
  p.first = malloc(1);
  p.second = malloc(1);
  free(p.first);
}                      // expect-error: 'p.second' leaks

void struct_field_ok(void) {
  struct pair p = {NULL, NULL};
  p.first = malloc(1);
  free(p.first);
}

// unsafe blocks: no diagnostics inside, but their effects still count
void escape(void) {
  char *own p = malloc(4);
  unsafe {
    char *q = p;       // unannotated pointer: allowed here
    q[0] = 1;
    free(p);
  }
}

void escape_still_tracks(void) {
  char *own p = malloc(4);
  unsafe {
    free(p);
  }
  free(p);             // expect-error: double free of 'p'
}

// switch and loops
int loops(int n) {
  char *own acc = NULL;
  for (int i = 0; i < n; i++) {
    char *own s = malloc(16);
    if (!s) break;
    switch (i % 3) {
    case 0: fill(s, 'a'); break;
    case 1: fill(s, 'b'); break;
    default: break;
    }
    free(acc);
    acc = s;
  }
  int r = acc ? acc[0] : 0;
  free(acc);
  return r;
}

void loop_leak(int n) {
  for (int i = 0; i < n; i++) {
    char *own s = malloc(16);
    if (i == 3) continue;  // expect-error: 's' leaks
    free(s);
  }
}

// moving into a callee, then reinitializing
void sink(char *own p) { free(p); }
void reinit(void) {
  char *own p = malloc(1);
  sink(p);
  p = malloc(2);
  sink(p);
}

void use_moved_in_loop(void) {
  char *own p = malloc(1);
  for (int i = 0; i < 2; i++)
    sink(p);           // expect-error: use of moved value 'p'
}                      // expect-error: 'p' may leak

// mut borrow ends at last use (NLL), even inside one block
int nll_mut(void) {
  int x = 1;
  int *mut(_) m = &x;
  *m += 1;
  int y = x;
  return y;
}

// conditional borrow
int cond_borrow(int c) {
  int x = 1, y = 2;
  const int *ref(_) r = c ? &x : &y;
  x = 5;               // expect-error: cannot assign to 'x' because it is borrowed
  return *r;
}

// function pointers stay unannotated
static int twice(int v) { return 2 * v; }
int fnptr(void) {
  int (*f)(int) = twice;
  return f(3);
}

// globals are not tracked
static const char *ref(static) greeting = "hi";
const char *ref(static) get_greeting(void) { return greeting; }
static int counter;
int *mut(static) get_counter(void) { return &counter; }
