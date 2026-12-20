// Calls through a function pointer are checked against the pointer type's
// signature: annotations written on it (directly, in a typedef or on a
// struct field) count, and unannotated pointers take the defaults.
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

struct sb {
  char *own data;
  size_t len;
};

typedef void sb_dtor(struct sb *own b);
typedef char *own make_fn(size_t n);

struct ops {
  void (*dtor)(struct sb *own b);
  size_t (*len)(const struct sb *b);
  void (*append)(struct sb *b, const char *s);
};

void free_twice(sb_dtor *del, struct sb *own b) {
  del(b);
  del(b); // expect-error: use of moved value 'b'
}

void vtable(const struct ops *o, struct sb *own b) {
  size_t n = o->len(b);
  (void)n;
  o->append(b, "x");
  o->dtor(b);
}

void vtable_shared_then_mut(const struct ops *o, struct sb *own b) {
  const char *d = b->data;
  o->append(b, "x"); // expect-error: cannot borrow '*b' as mutable because it is also borrowed as shared
  (void)d[0];
  o->dtor(b);
}

void owned_result(make_fn *mk) {
  char *p = mk(8);
  free(p);
}

void owned_result_leaks(make_fn *mk) {
  char *p = mk(8);
  (void)p;
} // expect-error: 'p' leaks

// unannotated: const pointers are shared borrows, so this is fine
size_t count(size_t (*f)(const char *), const char *s) {
  const char *keep = s;
  size_t n = f(s);
  return n + (keep[0] != 0);
}
