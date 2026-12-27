// f24 FIXED: memcpy, memmove, memset, strcpy, strncpy, strcat and strncat
// (libc, unannotated) return their first argument, so their value is that
// argument's value, as if written alone: `return memcpy(p, s, n)` moves p,
// `q = strcpy(buf, s)` borrows buf. `p = p` is a no-op for an owner.
//
// f24 FALSE POSITIVE: libc functions that return their first argument
// (memcpy, memmove, memset, strcpy, strncpy, strcat, stpcpy-style code)
// used the way their return value invites: as the value of the owner
// they were given.
//
//     char *own p = malloc(n + 1);
//     if (!p) return NULL;
//     p[n] = 0;
//     return memcpy(p, s, n);   // error: cannot take ownership of a
//                               // pointer returned by unannotated 'memcpy'
//                               // error: 'p' leaks
// and `p = memcpy(p, s, n);` is "assigning to 'p' leaks the owned pointer
// it held". The result is a borrow of the argument as far as lendle
// knows, which is right for a lifetime (it keeps `q = strcpy(buf, s)`
// tied to buf) but loses that the result *is* the first argument: the
// same pointer, so the same owner.
// The fix in user code is one more line (`memcpy(p, s, n); return p;`),
// so the cost is noise, not a wall. But it is noise in the helpers
// every codebase has (xmemdup, xstrdup, a zeroing allocator).
//
// Rust: `p.copy_from_slice(s); p` / `ptr::copy` returns nothing; a
// function returning its argument by value (`fn id(b: Box<T>) -> Box<T>`)
// moves it through, accepted.
// Matrix: `value_source__*` has assignment, statement expression, ?:,
// comma, cast and realloc as sources of an owner. Missing: a libc call
// that returns its first argument.
// Likely cause: system-header functions with no entry in core/check.c's
// builtin table (enum in core/core.h: B_MEMSET, B_MEMMOVE, B_STRTOL, ...)
// return "a plain pointer that may borrow from every argument": a call
// result with no place. Nothing says the result *is* argument 1, so
// return_stmt / assign see an unannotated call result and refuse to take
// ownership from it. A "returns its first argument" builtin kind, whose
// value is the argument's place, would cover the whole family.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

// (not a bounds test: its indexing and pointer arithmetic go unchecked)
#pragma lendle no_bounds

static char *own memdup0(const char *s, size_t n) {
  char *own p = malloc(n + 1);
  if (!p)
    return NULL;
  p[n] = 0;
  return memcpy(p, s, n);
}

static char *own dup(const char *s) {
  char *own p = malloc(strlen(s) + 1);
  if (!p)
    return NULL;
  return strcpy(p, s);
}

static char *own zalloc(size_t n) {
  char *own p = malloc(n);
  if (!p)
    return NULL;
  return memset(p, 0, n);
}

static char *own concat(const char *a, const char *b) {
  char *own p = malloc(strlen(a) + strlen(b) + 1);
  if (!p)
    return NULL;
  p = strcat(strcpy(p, a), b);
  return p;
}

// accepted: the result ignored
static char *own memdup0_ok(const char *s, size_t n) {
  char *own p = malloc(n + 1);
  if (!p)
    return NULL;
  memcpy(p, s, n);
  p[n] = 0;
  return p;
}

int main(void) {
  char *own a = memdup0("hello, world", 5);
  char *own b = dup("dup");
  char *own c = zalloc(8);
  char *own d = concat("con", "cat");
  char *own e = memdup0_ok("okay", 2);
  if (a && b && c && d && e)
    printf("%s %s [%s] %s %s\n", a, b, c, d, e);
  free(a);
  free(b);
  free(c);
  free(d);
  free(e);
  return 0;
}

// still errors: the result is the argument, with its lifetime and owner
static char *local_copy(const char *s) {
  char buf[8];
  return strcpy(buf, s); // expect-error: returning a reference to local variable 'buf'
}
static void moved_through(const char *s) {
  char *own p = malloc(8);
  if (!p)
    return;
  char *own q = memcpy(p, s, 1);
  free(p); // expect-error: use of moved value 'p'
  free(q);
}
