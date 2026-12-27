// Null tests: unlikely(), and tests made on a borrow holding an owned pointer's value.
#include <stdlib.h>
#include "lendle.h"

// (not a bounds test: its indexing and pointer arithmetic go unchecked)
#pragma lendle no_bounds

#define unlikely(x) __builtin_expect(!!(x), 0)
#define likely(x) __builtin_expect(!!(x), 1)

static int a(void) {
  char *own p = malloc(8);
  if (unlikely(p == NULL))
    return -1;
  free(p);
  return 0;
}

static int b(void) {
  char *own p = malloc(8);
  if (likely(p)) {
    free(p);
    return 0;
  }
  return -1;
}

static int c(void) {
  char *own p = malloc(8);
  char *cur = p;
  if (!cur)
    return -1;
  cur[0] = 0;
  free(p);
  return 0;
}

// arithmetic on p: a null cur says nothing about p
static int d(void) {
  char *own p = malloc(8);
  char *cur = p + 1;
  if (!cur)
    return -1; // expect-error: 'p' leaks
  free(p);
  return 0;
}

// cur equals p on one path and q on the other
static int e(int k) {
  char *own p = malloc(8);
  char *own q = malloc(8);
  char *cur;
  if (k)
    cur = p;
  else
    cur = q;
  if (!cur)
    return -1; // expect-error: 'q' leaks // expect-error: 'p' leaks
  free(p);
  free(q);
  return 0;
}

// cur pointed elsewhere afterwards
static int f(const char *s) {
  char *own p = malloc(8);
  const char *cur = p;
  cur = s;
  if (!cur)
    return -1; // expect-error: 'p' leaks
  free(p);
  return 0;
}

int main(void) { return a() + b() + c() + d() + e(1) + f("x"); }
