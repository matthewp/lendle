// h63 FIXED: *&x, (&x)->f, (&x)[0] and &*p are the same place.
//
// (as found:)
// h63 HOLE (and false positive): `*&x`, `(&x)->f` and `&*p` name the same
// place as `x`, `x.f` and `p`, but the checker loses the place: a free,
// move, write, borrow or drop through one of these forms is recorded
// nowhere. Hand-written code rarely says `*&p`; macros that take a pointer
// to the thing do so every time they are given `&x`:
//   #define FREE_AT(pp)    free(*(pp))            FREE_AT(&p)   -> free(*(&p))
//   #define SAFE_FREE(pp)  free(*(pp)), *(pp) = NULL
//   #define FIELD(x, f)    ((&(x))->f)
// Wrong code is accepted (double free, use after free), and correct code
// is rejected (after SAFE_FREE(&p), 'p' "leaks": neither the free nor the
// `*(&p) = NULL` was seen).
// Rust: `*&mut p` is `p`; `drop(*&mut p)` is E0507 and a second use E0382.
// Matrix: every cell writes the place in its plain form. Missing column:
// the spelling of the place expression (`*&x`, `(&x)->f`, `&*p`, `(x)`,
// `x[0]` for `*x`, through a macro).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

struct sb {
  char *own data;
  size_t len;
};
void sb_init(struct sb *uninit b, const char *s);
void sb_free(struct sb *drop b);

#define FREE_AT(pp) free(*(pp))
#define SAFE_FREE(pp) do { free(*(pp)); *(pp) = NULL; } while (0)
#define FIELD(x, f) ((&(x))->f)
#define CHECKED(p) (&*(p)) // "evaluate once, keep the type" helpers look like this

// (a) free through a macro given &p, then again
static void macro_free(void) {
  char *own p = strdup("a");
  FREE_AT(&p);
  free(p); // double free // expect-error: double free of 'p'
}

// (b) ...or used afterwards
static void macro_free_use(void) {
  char *own p = strdup("b");
  FREE_AT(&p);
  puts(p); // use after free // expect-error: after it was freed
  p = NULL;
}

// (c) a field through (&x)->f
static void macro_field(void) {
  struct sb b;
  sb_init(&b, "c");
  free(FIELD(b, data));
  free(b.data); // double free // expect-error: double free of 'b.data'
}

// (d) a parameter's field through &*p: the caller keeps a freed field
static void macro_param(struct sb *b) {
  free(CHECKED(b)->data);
} // expect-error: 'b->data' is moved out of a borrowed struct and not replaced

// (e) a move out through *&
static void move_out(void) {
  char *own p = strdup("e");
  char *own q = *&p;
  free(q);
  free(p); // double free // expect-error: use of moved value 'p'
}

// (f) a borrow taken through *& is no borrow
static void lost_borrow(void) {
  char *own p = strdup("f");
  const char *view = *&p;
  free(p); // expect-error: cannot free 'p' because it is borrowed
  puts(view); // use after free
}

// (g) a destructor given &*&b
static void double_drop(void) {
  struct sb b;
  sb_init(&b, "g");
  sb_free(&*&b);
  sb_free(&b); // double free // expect-error: cannot borrow 'b' while 'b.data' is moved out or freed
}

// (h) the false positive: this is correct
static void correct(void) {
  char *own p = strdup("h");
  SAFE_FREE(&p);
}

int main(int argc, char **argv) {
  (void)argv;
  struct sb b;
  sb_init(&b, "main");
  switch (argc) {
  case 1: macro_free(); break;
  case 2: macro_free_use(); break;
  case 3: macro_field(); break;
  case 4: macro_param(&b); break;
  case 5: move_out(); break;
  case 6: lost_borrow(); break;
  case 7: double_drop(); break;
  default: correct(); break;
  }
  sb_free(&b); // after macro_param: double free
  return 0;
}

void sb_init(struct sb *uninit b, const char *s) {
  b->data = strdup(s);
  b->len = strlen(s);
}
void sb_free(struct sb *drop b) { free(b->data); }
