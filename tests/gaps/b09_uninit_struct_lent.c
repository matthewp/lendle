// b09 BYPASS (h16): lending a struct launders its uninitialized owned
// fields. h16's fix makes `struct sb b; free(b.s);` an error, but passing
// `&b` to any function with a plain `T *` or `const T *` parameter is
// accepted (the callee reads garbage), and after a mutable loan the fields
// count as holding values ("after a
// local struct is passed by mut, its owned fields are assumed to be set":
// that was how init functions worked before `uninit` existed). Since
// `T *uninit` now says "this parameter may be uninitialized", a plain
// parameter should need an initialized struct, as &mut T does in Rust.
// The same happens for fresh malloc memory and inside an uninit function.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

// (not a bounds test: its indexing and pointer arithmetic go unchecked)
#pragma lendle no_bounds

struct sb {
  char *own s;
  size_t len;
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
  b->s[b->len] = 0;
}
size_t sb_len(const struct sb *b) { return b->s ? strlen(b->s) : 0; }
void sb_free(struct sb *drop b) { free(b->s); }

// (a) the init call was forgotten
void forgot_init(void) {
  struct sb b;
  sb_add(&b, 'x'); // realloc of a garbage pointer // expect-error: use of uninitialized owned pointer 'b.s'
  puts(b.s);
  sb_free(&b);
}

// (b) a shared loan doesn't launder, but the callee still reads garbage
void read_only(void) {
  struct sb b;
  printf("%zu\n", sb_len(&b)); // strlen of a garbage pointer // expect-error: use of uninitialized owned pointer 'b.s'
  b.s = NULL;
  free(b.s);
}

// (c) fresh heap memory
void heap(void) {
  struct sb *own h = malloc(sizeof *h);
  if (!h)
    return;
  sb_add(h, 'x'); // expect-error: use of uninitialized owned pointer 'h->s'
  sb_free(h);
  free(h);
}

// (d) an init function that never sets the field but passes the uninit check
void sb_init_bad(struct sb *uninit b) {
  b->len = 0;
  sb_add(b, 'x'); // expect-error: use of uninitialized owned pointer 'b->s'
}

int main(int argc, char **argv) {
  (void)argv;
  if (argc == 1)
    forgot_init();
  else if (argc == 2)
    read_only();
  else if (argc == 3)
    heap();
  else {
    struct sb b;
    sb_init_bad(&b);
    sb_free(&b);
  }
  return 0;
}
