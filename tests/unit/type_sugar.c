// Pointer types wrapped in the sugar clang 20 can produce for C are read
// through (tool/Annotations.cpp peel): a type tag behind a macro, a
// counted_by bound, typeof_unqual. [untracked-type] is the backstop for
// a pointer spelled some other way; every kind of type sugar clang has
// for C is peeled, so no C spelling reaches it (checked against clang
// 20.1's Type classes: the rest are C++, Objective-C, OpenCL and HLSL
// only).
#include <stddef.h>
#include <stdlib.h>
#include "lendle.h"

#define TAG __attribute__((btf_type_tag("user")))
struct tagged {
  size_t n;
  char *own TAG p;
};
struct counted {
  size_t n;
  char *own __attribute__((counted_by(n))) p;
};
struct plain {
  char *TAG p; // expect-error: pointer 'p' needs an ownership annotation
};

void tagged_take(struct tagged *x) {
  free(x->p);
} // expect-error: 'x->p' is moved out of a borrowed struct and not replaced before returning

void counted_take(struct counted *x) {
  free(x->p);
} // expect-error: 'x->p' is moved out of a borrowed struct and not replaced before returning

void counted_ok(struct counted *x) {
  free(x->p);
  x->p = NULL;
  x->n = 0;
}

void unqual(void) {
  __typeof_unqual__(char *own) q = malloc(1);
  (void)q;
} // expect-error: 'q' leaks
