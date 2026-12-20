// A 'void *own' result from a call given no owner (no own parameter, or
// NULL for each) is fresh memory, like malloc's: the owned fields of the
// struct it becomes start uninitialized, so filling them in isn't an
// overwrite. So user allocator wrappers (xmalloc, xrealloc(NULL, n)) work
// like malloc. In exchange, a checked function can't return a pointer
// whose owned fields hold values as 'void *own'.
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

struct q { char *own s; int n; };

void *own xmalloc(size_t n);
void *own xrealloc(void *own p, size_t n);
struct q *own qalloc(void); // typed: its fields are taken to be set

struct q *own a(void) {
  struct q *own q = xrealloc(NULL, sizeof *q);
  *q = (struct q){0};
  return q;
}
struct q *own b(void) {
  struct q *own q = xmalloc(sizeof *q);
  q->s = NULL;
  return q;
}
struct q *own c(void) {
  struct q *own q = realloc(NULL, sizeof *q);
  if (!q)
    abort();
  q->s = strdup("x");
  return q;
}
struct q *own grow(struct q *own old) {
  struct q *own q = xrealloc(old, 2 * sizeof *q); // given an owner: not fresh
  q->s = NULL; // expect-error: assigning to 'q->s' leaks the owned pointer it held
  return q;
}
struct q *own typed(void) {
  struct q *own q = qalloc();
  q->s = NULL; // expect-error: assigning to 'q->s' leaks the owned pointer it held
  return q;
}

// what a checked 'void *own' function may return
void *own mk_ok(void) {
  struct q *own q = malloc(sizeof *q);
  if (!q)
    abort();
  q->s = NULL;
  return q;
}
void *own mk_raw(size_t n) {
  void *own p = malloc(n);
  if (!p)
    abort();
  return p;
}
void *own mk_bad(void) {
  struct q *own q = malloc(sizeof *q);
  if (!q)
    abort();
  q->s = strdup("x");
  return q; // expect-error: returning 'q' as 'void *own' leaks 'q->s', which it owns
}
void *own pass_on(struct q *own q) {
  return q; // expect-error: returning 'q' as 'void *own' leaks 'q->s'
}
