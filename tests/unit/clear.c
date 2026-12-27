// T *clear p: release what the struct owns and leave it empty (Rust's
// Vec::clear, or mem::take of each field). The callee must leave every
// owned field NULL; at the call the fields must hold values (or NULL), and
// afterwards they are NULL, so the struct can be used again, cleared again
// or dropped. Unlike drop, it doesn't end the struct's life.
// T *own *clear pp: *pp is freed (or moved) and set to NULL (Curl_safefree).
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
void sb_drop(struct sb *drop b) {
  free(b->s);
}

// --- callee side

void sb_clear(struct sb *clear b) {
  free(b->s);
  b->s = NULL;
  b->len = 0;
}
char *own sb_take(struct sb *clear b) {
  char *own s = b->s;
  b->s = NULL;
  b->len = 0;
  return s;
}
void two_clear(struct two *clear t) {
  free(t->name);
  t->name = NULL;
  sb_clear(&t->body); // a nested clear leaves its fields NULL
}
void clear_keeps(struct sb *clear b) {
  b->len = 0;
} // expect-error: 'b->s' still holds an owned pointer when the function returns, but 'b' is a clear parameter
char *own take_no_null(struct sb *clear b) {
  char *own s = b->s;
  b->len = 0;
  return s; // expect-error: 'b->s' is freed or moved out but not set to NULL when the function returns, but 'b' is a clear parameter
}
void free_no_null(struct sb *clear b) {
  free(b->s);
} // expect-error: 'b->s' is freed or moved out but not set to NULL
void clear_through(struct sb *b) {
  sb_clear(b); // a borrowed struct can be cleared: it stays valid
}
void clear_then_drop_ok(struct sb *drop b) {
  sb_clear(b);
}
void safefree(char *own *clear pp) {
  free(*pp);
  *pp = NULL;
}
void safefree_bad(char *own *clear pp) {
  free(*pp);
} // expect-error: '*pp' is freed or moved out but not set to NULL

// --- caller side

void reuse(void) {
  struct sb b;
  sb_init(&b);
  sb_add(&b, 'x');
  sb_clear(&b);
  sb_add(&b, 'y'); // fine: cleared, not dropped
  sb_clear(&b);
  sb_clear(&b); // clearing twice is fine
  sb_drop(&b);
}
void field_null_after(void) {
  struct sb b;
  sb_init(&b);
  sb_add(&b, 'x');
  sb_clear(&b);
  free(b.s); // fine: NULL
}
char *own take(void) {
  struct sb b;
  sb_init(&b);
  sb_add(&b, 'x');
  return sb_take(&b); // nothing left to leak
}
void nested(void) {
  struct two t;
  t.name = strdup("n");
  sb_init(&t.body);
  two_clear(&t);
  free(t.name);
  free(t.body.s);
}
void after_drop(void) {
  struct sb b;
  sb_init(&b);
  sb_drop(&b);
  sb_clear(&b); // expect-error: cannot borrow 'b' while 'b.s' is moved out or freed
}
void uninit_fields(void) {
  struct sb b;
  sb_clear(&b); // expect-error: use of uninitialized owned pointer 'b.s'
}
void safefree_use(void) {
  char *own p = strdup("x");
  safefree(&p);
  safefree(&p); // fine: NULL
  free(p);
}
void drop_then_memset(struct sb *drop b) {
  free(b->s);
  memset(b, 0, sizeof *b); // zeroing after a free is fine
}
