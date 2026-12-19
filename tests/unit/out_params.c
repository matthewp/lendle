// Owned out-parameters: getline & co. and T *own * parameters, and
// pointers a libc call stores through a T ** argument.
#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

void cat(FILE *f) {
  char *line = NULL;
  size_t cap = 0;
  while (getline(&line, &cap, f) > 0)
    fputs(line, stdout);
  free(line);
}

void cat_leaks(FILE *f) {
  char *line = NULL;
  size_t cap = 0;
  while (getline(&line, &cap, f) > 0)
    fputs(line, stdout);
} // expect-error: 'line' leaks

void reuse_after_free(FILE *f) {
  char *line = NULL;
  size_t cap = 0;
  if (getline(&line, &cap, f) < 0) {
    free(line);
    return;
  }
  free(line);
  if (getline(&line, &cap, f) > 0) // expect-error: use of 'line' after it was freed
    fputs(line, stdout);
  free(line);
}

// a T *own * parameter: *out may hold a value or not; whatever the callee
// does, it must leave one there
void make(char *own *out) { *out = strdup("x"); }
void remake(char *own *out) {
  free(*out);
  *out = strdup("y");
}
void unmake(char *own *out) {
  free(*out);
} // expect-error: '*out' is moved out of a borrowed struct and not replaced before returning

void caller(void) {
  char *p = NULL;
  make(&p);
  remake(&p);
  free(p);
}

void caller_leaks(void) {
  char *p = NULL;
  make(&p);
} // expect-error: 'p' leaks

// fields of nested members of fresh memory start uninitialized
struct box { char *own data; };
struct outer { struct box in; int k; };
struct outer *own outer_new(void) {
  struct outer *o = malloc(sizeof *o);
  if (!o)
    exit(1);
  o->in.data = strdup("x");
  o->k = 0;
  return o;
}

// strtok_r keeps a pointer into buf in save
void tokens(void) {
  char *buf = strdup("a b");
  if (!buf)
    return;
  char *save = NULL;
  char *t = strtok_r(buf, " ", &save);
  free(buf); // expect-error: cannot free 'buf' because it is borrowed
  t = strtok_r(NULL, " ", &save);
  if (t)
    puts(t);
}
