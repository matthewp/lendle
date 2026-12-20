// h65 FIXED: an argument by decay is its element (the one place of a
// one-element array), for borrows, effects and defaults alike.
//
// h65 HOLE (as found): an array of structs passed by decay. `struct sb t[1];
// sb_free(t);` gives the destructor a pointer to t[0], but the `drop`
// (also `clear`, `uninit`) effect isn't applied to the element: `&t[0]`
// is handled (a weak update, matrix cell caller_drop__element), plain `t`
// is not. The one-element array is a real idiom: it makes a struct pass by
// reference without `&` (GMP's `typedef __mpz_struct mpz_t[1];`, `jmp_buf`,
// `va_list` on some ABIs), so every init / clear call on such a type has
// this shape. An array field (`sb_free(c->bufs)`) is the same.
// Rust: fn sb_free(b: Sb) takes the element by value: `sb_free(t[0])`
// twice is E0508 / E0382; with Option<Sb> elements the second take() is
// None. No form of the call leaves the element both freed and usable.
// Matrix: the element column of the caller-effect rows writes `&t[i]`
// only. Missing: array decay as the argument form (local array, array
// field, typedef'd array type).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

struct sb {
  char *own data;
  size_t len;
};
typedef struct sb sb_t[1]; // the mpz_t idiom
void sb_init(struct sb *uninit b, const char *s);
void sb_free(struct sb *drop b);
void sb_reset(struct sb *clear b);

struct conn {
  struct sb bufs[1];
};

// (a) dropped by decay, then freed again
static void decay_drop(void) {
  sb_t b;
  sb_init(b, "a");
  sb_free(b);
  free(b[0].data); // double free // expect-error: use of moved value 'b[].data'
}

// (b) dropped twice
static void decay_drop_twice(void) {
  sb_t b;
  sb_init(b, "b");
  sb_free(b);
  sb_free(b); // double free // expect-error: cannot borrow 'b' while 'b[].data' is moved out or freed
}

// (c) the same with &b[0] is caught
static void element_drop(void) {
  sb_t b;
  sb_init(&b[0], "c");
  sb_free(&b[0]);
  free(b[0].data); // expect-error: use of moved value 'b[].data'
}

// (d) an array field of a parameter: the caller's struct is left freed
static void field_decay(struct conn *c) {
  sb_free(c->bufs);
} // expect-error: 'c->bufs[].data' is moved out of a borrowed struct and not replaced

// (e) initialised twice (the first buffer leaks), dropped without being set
static void init_twice(void) {
  sb_t b;
  sb_init(b, "e1");
  sb_init(b, "e2"); // expect-error: passing 'b[]' as uninit leaks 'b[].data', which still holds an owned pointer
  sb_free(b);
}
static void never_init(void) {
  sb_t b;
  sb_free(b); // frees an uninitialized pointer // expect-error: use of uninitialized owned pointer
}

int main(int argc, char **argv) {
  (void)argv;
  struct conn c;
  sb_init(&c.bufs[0], "main");
  switch (argc) {
  case 1: decay_drop(); break;
  case 2: decay_drop_twice(); break;
  case 3: field_decay(&c); break;
  case 4: init_twice(); break;
  case 5: never_init(); break;
  default: element_drop(); break;
  }
  sb_free(&c.bufs[0]); // after field_decay: double free
  return 0;
}

void sb_init(struct sb *uninit b, const char *s) {
  b->data = strdup(s);
  b->len = strlen(s);
}
void sb_free(struct sb *drop b) { free(b->data); }
void sb_reset(struct sb *clear b) {
  free(b->data);
  b->data = NULL;
}
