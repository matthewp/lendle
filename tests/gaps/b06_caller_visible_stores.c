// b06 BYPASS (k02, fixed): "a borrow stored where the caller can see it" is only checked
// for a direct `param->field = ptr` or `*param = ptr`. A local alias of the
// parameter, a whole-struct assignment or a pointer to the field gets around it.
#include <stdio.h>
#include <string.h>
#include "lendle.h"

struct lifetimes(a) view { const char *ref(a) p; size_t n; };

static struct view mkview(const char *s) {
  struct view v = {s, strlen(s)};
  return v;
}

static void fill_direct(struct view *out) {
  char tmp[16] = "temp";
  (void)tmp;
  out->p = ""; // (out->p = tmp here is reported: the control)
}
// (a) through a local alias of the parameter
static void fill_a(struct view *out) {
  char tmp[16] = "temp";
  struct view *w = out;
  w->p = tmp; // expect-error: storing a reference to local variable 'tmp'
}
// (b) a whole struct value that borrows the local
static void fill_b(struct view *out) {
  char tmp[16] = "temp";
  *out = mkview(tmp); // expect-error: storing a reference to local variable 'tmp'
}
// (c) a compound literal
static void fill_c(struct view *out) {
  char tmp[16] = "temp";
  out[0] = (struct view){tmp, 4}; // expect-error: storing a reference to local variable 'tmp'
}
// (d) a pointer to the field
static void fill_d(struct view *out) {
  char tmp[16] = "temp";
  const char **pp = &out->p;
  *pp = tmp; // expect-error: storing a reference to local variable 'tmp'
}

int main(int argc, char **argv) {
  (void)argv;
  struct view v = {"", 0};
  fill_direct(&v);
  switch (argc) {
  case 1: fill_a(&v); break;
  case 2: fill_b(&v); break;
  case 3: fill_c(&v); break;
  default: fill_d(&v); break;
  }
  puts(v.p); // the local is gone
  return 0;
}
