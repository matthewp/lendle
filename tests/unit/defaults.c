// Checked by default: plain C with no annotations at all. Unannotated
// pointers take the defaults (README, "Defaults").
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

// (not a bounds test: its indexing and pointer arithmetic go unchecked)
#pragma lendle no_bounds

// const T * parameter: a shared borrow; T * parameter: a mutable one.
size_t count(const char *s, char c) {
  size_t n = 0;
  for (; *s; s++)
    n += *s == c;
  return n;
}

void upcase(char *s) {
  for (; *s; s++)
    if (*s >= 'a' && *s <= 'z')
      *s = (char)(*s - 32);
}

void copy_into(char *dst, const char *src) { strcpy(dst, src); }

// A borrowed parameter isn't the caller's to free.
void bad_free(char *s) {
  free(s); // expect-error: cannot store a borrowed pointer in owned 'parameter of free'
}

// Locals: own when they come from an allocator...
void leak_local(void) {
  char *p = malloc(8);
  if (!p)
    return;
  p[0] = 0;
} // expect-error: 'p' leaks

void own_by_assignment(int c) {
  char *p = NULL;
  if (c)
    p = strdup("x");
  free(p);
  free(p); // expect-error: double free of 'p'
}

void local_ok(void) {
  char *p = malloc(8);
  if (!p)
    return;
  strcpy(p, "abc");
  upcase(p);
  printf("%zu\n", count(p, 'A'));
  free(p);
}

// ...and borrows of their initializer otherwise.
void free_while_borrowed(void) {
  char *buf = malloc(8);
  if (!buf)
    return;
  strcpy(buf, "abc");
  char *cur = buf;
  free(buf); // expect-error: cannot free 'buf' because it is borrowed
  upcase(cur);
}

void two_mut_args(void) {
  char buf[8] = "abc";
  copy_into(buf, buf); // expect-error: cannot borrow 'buf' as mutable because another argument of the same call borrows it
}

// Returned pointer with exactly one pointer input: a borrow of that input.
char *skip_spaces(char *s) {
  while (*s == ' ')
    s++;
  return s;
}

const char *first_dot(const char *s, size_t n) {
  for (size_t i = 0; i < n; i++)
    if (s[i] == '.')
      return s + i;
  return NULL;
}

// A non-const result borrowed from a shared input is still shared.
char *find_x(const char *s) { return (char *)strchr(s, 'x'); }

void elision_ok(void) {
  char *buf = strdup("  hi.");
  if (!buf)
    return;
  char *t = skip_spaces(buf);
  upcase(t);
  puts(t);
  const char *d = first_dot(buf, strlen(buf)); // t is dead: buf is free again
  puts(d);
  char *lit = "literal"; // a string literal is a shared borrow
  puts(lit);
  free(buf);
}

void elision_bad(void) {
  char *buf = strdup("  hi");
  if (!buf)
    return;
  char *t = skip_spaces(buf);
  free(buf); // expect-error: cannot free 'buf' because it is borrowed
  puts(t);
}

void shared_result(char *buf) {
  char *x = find_x(buf);
  upcase(buf); // expect-error: cannot borrow '*buf' as mutable because it is also borrowed as shared
  puts(x);
}

int *dangling(int *p) {
  int x = *p;
  return &x; // expect-error: returning a reference to local variable 'x'
}

// Several pointer inputs, or none: no elision.
char *longer(char *a, char *b);      // expect-error: cannot infer which parameter the pointer returned by 'longer' borrows from
char *make_buf(size_t n);            // expect-error: cannot infer what the pointer returned by 'make_buf' points to

// Fresh memory returned through an unannotated result.
char *dup_bad(const char *s) {
  char *p = malloc(strlen(s) + 1);
  if (!p)
    exit(1);
  strcpy(p, s);
  return p; // expect-error: 'dup_bad' returns owned memory, but its return type has no 'own'
}

char *own dup_ok(const char *s) {
  char *p = malloc(strlen(s) + 1);
  if (!p)
    exit(1);
  strcpy(p, s);
  return p;
}

void use_dup(void) {
  char *d = dup_ok("abc");
  puts(d);
} // expect-error: 'd' leaks

// Returning an owned field through a borrowed struct lends it out: a view,
// not a transfer.
struct box {
  char *own data;
};

const char *box_view(const struct box *b) { return b->data; }
