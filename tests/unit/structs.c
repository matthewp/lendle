#include <stddef.h>
#include <string.h>
#include "borrow.h"
#pragma bc checked

struct lifetimes(a) view { const char *ref(a) p; size_t n; };
struct lifetimes(a, b) two { const char *ref(a) x; const char *ref(b) y; };
struct bad { char *p; };                          // expect-error: pointer 'p' needs an ownership annotation
struct lifetimes(a) bad2 { const char *ref(c) p; }; // expect-error: lifetime 'c' is not declared

lifetimes(a) struct LT(view, a) make(const char *ref(a) s) {
  struct LT(view, a) v = {s, strlen(s)};
  return v;
}

lifetimes(a) struct LT(view, a) make_local(const char *ref(a) s) {
  char tmp[8] = "abc";
  struct LT(view, a) v = {tmp, 3};
  (void)s;
  return v;                    // expect-error: returning a reference to local variable 'tmp'
}

lifetimes(a) const char *ref(a) first(const struct LT(view, a) *ref(_) v) {
  return v->p;                 // the view's lifetime, not the pointer's
}

lifetimes(a, b) const char *ref(a) wrong(const struct LT(two, a, b) *ref(_) t) {
  return t->y;                 // expect-error: returned borrow has lifetime 'b' but the signature promises 'a'
}

lifetimes(a, b) const char *ref(a) right(const struct LT(two, a, b) *ref(_) t) {
  return t->x;
}

void caller(void) {
  char buf[16] = "hello";
  struct LT(view, _) v = make(buf);
  const char *ref(_) f = first(&v);
  buf[0] = 'j';                // expect-error: cannot assign to 'buf[]' because it is borrowed
  (void)f;
}

void caller_ok(void) {
  char buf[16] = "hello";
  struct LT(view, _) v = make(buf);
  size_t n = v.n;
  buf[0] = 'j';                // v is dead: fine
  (void)n;
}

void dangling_view(void) {
  struct LT(view, _) v = {NULL, 0};
  {
    char tmp[4] = "abc";
    v = make(tmp);
  }                            // expect-error: 'tmp' does not live long enough
  (void)v.n;
}
