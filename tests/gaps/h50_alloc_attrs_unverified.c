// h50 HOLE: the allocator attributes are trusted at every call but nothing
// in a checked body is held to them:
//  (a) zalloc_like ("...zeroed, like calloc") on a function that returns
//      malloc memory: the caller's `free(b->s)` on a "NULL" field frees
//      garbage;
//  (b) realloc_like ("takes its argument only when the result isn't NULL")
//      on a function that frees the block when it fails: the caller still
//      owns it and frees it again;
//  (c) alloc_like ("new memory, fields hold nothing") on a constructor that
//      fills an owned field: the caller's free(b) leaks it unseen.
// on_ok/on_err, uninit, drop and clear bodies are checked against their
// annotation; these three aren't.
// Rust: GlobalAlloc is an unsafe trait for this reason; the safe versions
// are types (Box<MaybeUninit<T>>, Result<Box<T>, Box<T>>).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

struct box {
  char *own s;
};

zalloc_like void *own xzalloc(size_t n) {
  return malloc(n); // expect-error: 'xzalloc' is zalloc_like but returns memory that isn't zeroed
}

realloc_like void *own xrealloc(void *own p, size_t n) {
  void *own q = realloc(p, n);
  if (!q) {
    free(p); // "no leaks on failure"
    return NULL; // expect-error: owned parameter 'p' is moved or freed, but the caller keeps it on a return that fails
  }
  return q;
}

alloc_like struct box *own box_new(const char *s) {
  struct box *own b = malloc(sizeof *b);
  if (!b)
    return NULL;
  b->s = strdup(s);
  return b; // expect-error: 'box_new' is alloc_like but returns a struct whose owned fields hold values
}

void zeroed(void) {
  struct box *own b = xzalloc(sizeof *b);
  if (!b)
    return;
  free(b->s); // "NULL": really uninitialized
  free(b);
}

void grow(char *own p) {
  char *own q = xrealloc(p, (size_t)-1 / 2); // fails
  if (!q) {
    free(p); // still ours, says realloc_like: double free
    return;
  }
  free(q);
}

void fresh(void) {
  struct box *own b = box_new("x");
  if (!b)
    return;
  free(b); // leaks b->s: "fresh memory has no fields to free"
}

int main(int argc, char **argv) {
  (void)argv;
  if (argc == 1)
    zeroed();
  else if (argc == 2)
    grow(malloc(8));
  else
    fresh();
  return 0;
}
