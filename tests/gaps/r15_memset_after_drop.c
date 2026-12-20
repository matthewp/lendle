// r15 (curl trial): memset() couldn't re-initialise a struct whose fields
// were dropped (curl: urlset_clear() does free_urlhandle(u); memset(u, 0,
// sizeof(*u))). memset(p, 0, n) now does what `*p = (T){0}` does.
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

struct U {
  char *own a;
  char *own b;
};
void ufree(struct U *drop u) {
  free(u->a);
  free(u->b);
}
void clear_memset(struct U *u) {
  ufree(u);
  memset(u, 0, sizeof(*u));
}
void clear_literal(struct U *u) {
  ufree(u);
  *u = (struct U){0};
}
void clear_nonzero(struct U *u) {
  ufree(u);
  memset(u, 1, sizeof(*u)); // expect-error: cannot borrow '*u' while
} // expect-error: 'u->a' is moved out of a borrowed struct // expect-error: 'u->b' is moved out of a borrowed struct
