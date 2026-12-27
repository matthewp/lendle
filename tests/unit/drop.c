// T *drop p: a destructor for a struct the caller owns (Rust's
// drop_in_place, or a Drop impl). The callee must free, move out or null
// every owned field before it returns; at the call the fields must hold
// values (or null), and afterwards they are moved out, so using them, or
// the struct, is an error until it is set up again (an init function or
// assignments). The mirror of T *uninit.
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

// (not a bounds test: its indexing and pointer arithmetic go unchecked)
#pragma lendle no_bounds

struct sb {
  char *own s;
  size_t len;
};
struct two {
  char *own name;
  struct sb body;
};

void sb_init(struct sb *uninit b) {
  b->s = NULL;
  b->len = 0;
}
void sb_add(struct sb *b, char c) {
  char *own n = realloc(b->s, b->len + 2);
  if (!n)
    abort();
  b->s = n;
  b->s[b->len++] = c;
}
void sb_free(struct sb *drop b) {
  free(b->s);
}
void sb_free_null(struct sb *drop b) {
  free(b->s);
  b->s = NULL;
}
char *own sb_take(struct sb *drop b) {
  char *own s = b->s;
  return s;
}
void sb_forget(struct sb *drop b) {
  b->len = 0;
} // expect-error: 'b->s' still holds an owned pointer when the function returns, but 'b' is a drop parameter
void sb_free_some(struct sb *drop b, int k) {
  if (k)
    free(b->s);
} // expect-error: 'b->s' still holds an owned pointer when the function returns
void two_free(struct two *drop t) {
  free(t->name);
  sb_free(&t->body);
}
void two_free_half(struct two *drop t) {
  free(t->name);
} // expect-error: 't->body.s' still holds an owned pointer

void use(void) {
  struct sb b;
  sb_init(&b);
  sb_add(&b, 'x');
  sb_free(&b);
}

void reuse(void) {
  struct sb b;
  sb_init(&b);
  sb_add(&b, 'x');
  sb_free(&b);
  sb_init(&b); // set up again after the drop
  sb_add(&b, 'y');
  char *own s = sb_take(&b);
  free(s);
}

void reassign(void) {
  struct sb b;
  sb_init(&b);
  sb_free(&b);
  b.s = strdup("x"); // not an overwrite: b.s was moved out
  sb_free(&b);
}

void use_after_drop(void) {
  struct sb b;
  sb_init(&b);
  sb_add(&b, 'x');
  sb_free(&b);
  b.s[0] = 'y'; // expect-error: use of moved value 'b.s'
}

void borrow_after_drop(void) {
  struct sb b;
  sb_init(&b);
  sb_free(&b);
  sb_add(&b, 'x'); // expect-error: cannot borrow 'b' while 'b.s' is moved out or freed
}

void double_drop(void) {
  struct sb b;
  sb_init(&b);
  sb_free(&b);
  sb_free(&b); // expect-error: cannot borrow 'b' while 'b.s' is moved out or freed
}

void drop_uninit(void) {
  struct sb b;
  sb_free(&b); // expect-error: use of uninitialized owned pointer 'b.s'
}

void free_after_drop(void) {
  struct sb b;
  sb_init(&b);
  sb_free(&b);
  free(b.s); // expect-error: use of moved value 'b.s'
}

void leak_without_drop(void) {
  struct sb b;
  sb_init(&b);
  sb_add(&b, 'x');
} // expect-error: 'b.s' leaks

// on the heap: drop the fields, then free the struct
void heap(void) {
  struct sb *own h = malloc(sizeof *h);
  if (!h)
    return;
  sb_init(h);
  sb_add(h, 'x');
  sb_free(h);
  free(h);
}

// a drop through a plain mutable borrow leaves the caller's struct empty
void through_borrow(struct sb *b) {
  sb_free(b);
} // expect-error: 'b->s' is moved out of a borrowed struct and not replaced before returning

// ...unless it is itself a drop parameter
void through_drop(struct sb *drop b) {
  sb_free(b);
}

// a nested struct dropped by its own destructor
void nested(void) {
  struct two t;
  t.name = strdup("n");
  sb_init(&t.body);
  two_free(&t);
}

// function pointer types must agree on drop
void (*dtor_ok)(struct sb *drop) = sb_free;
void (*dtor_bad)(struct sb *) = sb_free; // expect-error: parameter 1 is a drop parameter in the function but not in the pointer type
