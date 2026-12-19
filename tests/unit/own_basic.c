#include <stdlib.h>
#include <string.h>
#include "lendle.h"
#pragma lendle checked

void consume(char *own p) { free(p); }
size_t len(const char *ref(_) s) { return strlen(s); }

int ok(void) {
  char *own p = malloc(10);
  if (!p) return 1;
  p[0] = 0;
  size_t n = len(p);
  char *own q = p;
  consume(q);
  return (int)n;
}

int use_after_move(void) {
  char *own p = malloc(10);
  if (!p) return 1;
  char *own q = p;
  p[0] = 1;            // expect-error: use of moved value 'p'
  free(q);
  return 0;
}

void double_free(void) {
  char *own p = malloc(10);
  free(p);
  free(p);             // expect-error: double free of 'p'
}

void uaf(void) {
  char *own p = malloc(10);
  free(p);
  len(p);              // expect-error: use of 'p' after it was freed
}

int leak(int c) {
  char *own p = malloc(10);
  if (c) return 1;     // expect-error: 'p' leaks
  free(p);
  return 0;
}

void leak_param(char *own p, int c) {
  if (c) free(p);
}                      // expect-error: owned parameter 'p' leaks

void discard(void) {
  malloc(3);           // expect-error: is discarded
}

void maybe(int c) {
  char *own p = malloc(1);
  if (c) free(p);
}                      // expect-error: 'p' may leak

void overwrite(void) {
  char *own p = malloc(1);
  p = malloc(2);       // expect-error: assigning to 'p' leaks
  free(p);
}

char *bad_ret(void) { return 0; } // expect-error: cannot infer what the pointer returned by 'bad_ret' points to
