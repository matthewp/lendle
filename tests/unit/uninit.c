// T *uninit p: a mutable borrow of storage whose owned fields hold nothing
// yet (Rust's &mut MaybeUninit<T>). The callee sets every one before it
// returns; the caller can't pass storage that still owns something.
// Zeroed memory (calloc, memset(.., 0, ..)) holds null owned fields.
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

struct sb {
  char *own data;
  size_t len;
};
struct pair {
  char *own a;
  struct sb s;
};

void sb_init(struct sb *uninit b) {
  b->data = malloc(16);
  b->len = 0;
}

void sb_init_null(struct sb *uninit b) {
  b->data = NULL;
  b->len = 0;
}

void sb_init_half(struct sb *uninit b) {
  b->len = 0;
} // expect-error: 'b->data' is not initialized before returning, but 'b' is an uninit parameter

void pair_init(struct pair *uninit p) {
  p->a = strdup("a");
  sb_init(&p->s);
}

void pair_init_half(struct pair *uninit p) {
  p->a = strdup("a");
} // expect-error: 'p->s.data' is not initialized before returning

int caller(void) {
  struct sb b;
  sb_init(&b);
  sb_init(&b); // expect-error: passing 'b' as uninit leaks 'b.data', which still holds an owned pointer
  free(b.data);
  struct sb *own h = malloc(sizeof *h);
  if (!h)
    return 1;
  sb_init(h);
  free(h->data);
  free(h);
  return 0;
}

// zeroed storage: owned fields are null, so assigning or freeing them is fine
void zeroed(void) {
  struct pair p;
  memset(&p, 0, sizeof p);
  p.a = strdup("a");
  free(p.a);
  free(p.s.data);
}

void zero_leaks(void) {
  struct sb b = {strdup("x"), 1};
  memset(&b, 0, sizeof b); // expect-error: assigning to 'b.data' leaks the owned pointer it held
}

struct pair *own pair_new(const char *x) {
  struct pair *own p = calloc(1, sizeof *p);
  if (!p)
    return NULL;
  p->a = strdup(x);
  if (!p->a)
    goto fail;
  return p;
fail:
  free(p->a);
  free(p->s.data);
  free(p);
  return NULL;
}
