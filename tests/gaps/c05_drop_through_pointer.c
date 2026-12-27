// c05 (cgull trial, false positive 1, the most common one): a destructor
// that takes a pointer to a struct the caller owns. After a local struct is
// passed by `mut`, its owned fields count as still owned, and nothing could
// say "this function empties it", so `struct sb b; sb_init(&b); ...
// sb_free(&b);` was reported as a leak. In cgull this hit 19 call sites
// (`call(&a, ...)` frees a.s at every binding call).
//
// Fixed with an annotation, the mirror of `uninit`: `struct sb *drop b`
// (Rust's drop_in_place). The plain-`T *` version is still reported, as it
// must be: a function that takes `struct sb *` may leave b.s in place.
#include <stdlib.h>
#include "lendle.h"

// (not a bounds test: its indexing and pointer arithmetic go unchecked)
#pragma lendle no_bounds

struct sb { char *own s; size_t len; };
void sb_init(struct sb *uninit b) { b->s = NULL; b->len = 0; }
void sb_add(struct sb *b, char c) { char *own n = realloc(b->s, b->len + 2); if (!n) abort(); b->s = n; b->s[b->len++] = c; }
void sb_free(struct sb *drop b) { free(b->s); }
void sb_free_plain(struct sb *b) { free(b->s); b->s = NULL; }
void use(void) {
  struct sb b;
  sb_init(&b);
  sb_add(&b, 'x');
  sb_free(&b);
}
void use_plain(void) {
  struct sb b;
  sb_init(&b);
  sb_add(&b, 'x');
  sb_free_plain(&b);
} // expect-error: 'b.s' leaks
struct sb *own sb_new(void);
void sb_delete(struct sb *own b) { free(b->s); free(b); }
void use2(void) { struct sb *b = sb_new(); sb_add(b, 'x'); sb_delete(b); }

// cgull's binding calls: the argument buffer is consumed by every call
int call(struct sb *drop args, const char *name);
int kv_put(const char *k) {
  struct sb a;
  sb_init(&a);
  sb_add(&a, k[0]);
  int r = call(&a, "kv_put");
  sb_init(&a);
  sb_add(&a, 'y');
  return r + call(&a, "kv_get");
}
