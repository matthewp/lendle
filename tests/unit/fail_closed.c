// Fail closed (docs/core.md): what lendle can't name, classify or evaluate
// is an error with a stable tag, never silently skipped. One case per tag,
// with the spelling that is accepted next to it. ([untracked-type] is a
// backstop for a pointer type spelled in a way the front end doesn't
// peel; [nesting-depth] is in tests/gaps/k09.)
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

struct h {
  char *own s;
};
lifetimes(a) struct h *mut(a) pick(struct h *mut(a) x, struct h *mut(a) y);
void h_drop(struct h *drop p);
void use(const char *s);

// [untracked-place]: an owner read through storage a call returned
void place(struct h *a, struct h *b) {
  free(pick(a, b)->s); // expect-error: [untracked-place]
}
void place_ok(struct h *a) {
  free(a->s);
  a->s = NULL;
}

// [untracked-place] (store): an owner assigned through one of two places
void store(struct h *a, struct h *b, int c) {
  (c ? a : b)->s = strdup("x"); // expect-error: [untracked-place]
}

// [untracked-effect]: an effect on what a call's result points to
void effect(struct h *a, struct h *b) {
  h_drop(pick(a, b)); // expect-error: [untracked-effect]
}

// [annotation-arg]: a status lendle can't evaluate

ok_if(1.5) int status(int x); // expect-error: [annotation-arg]
ok_if(0) int status_ok(char *own *uninit on_ok out);

// [untracked-fnptr]: a function pointer value lendle can't name (an object
// pointer made into an annotated function pointer type)
typedef void (*visit_fn)(struct h *p);
void *ref(static) lookup(int i);
void fnptr(int i) {
  void (*f)(struct h *drop p) = (void (*)(struct h *drop))lookup(i); // expect-error: [untracked-fnptr]
  (void)f;
}

// [repointed-param]: a contract parameter pointed elsewhere
void repoint(struct h *uninit p, struct h *spare) {
  p = spare; // expect-error: [repointed-param]
  (void)p;
}
void repoint_ok(struct h *uninit p, struct h *spare) {
  struct h *q = spare;
  p->s = NULL;
  (void)q;
}

// a va_arg of an owner: [untracked-place]
void take_all(int n, ...) {
  va_list ap;
  va_start(ap, n);
  for (int i = 0; i < n; i++) {
    char *own s = va_arg(ap, char *); // expect-error: [untracked-place]
    free(s);
  }
  va_end(ap);
}

// ...and an owner passed in the `...` of a function that isn't known to
// only lend it: [untracked-effect]. printf- and scanf-style functions (a
// format attribute) and libc lend them.
void log_line(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void variadic_caller(void) {
  char *own a = strdup("a");
  char *own b = strdup("b");
  log_line("%s", a); // lent
  take_all(1, b); // expect-error: lendle can't tell whether 'take_all' takes the owner passed in its '...' ('b'
  take_all(1, strdup("c")); // expect-error: (the result of 'strdup'
  free(a);
}
