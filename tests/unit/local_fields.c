// Passing a local struct by mut lets the callee replace its owned fields,
// but they are still owned afterwards and must be freed. Found while making
// lendle's C core check itself: the leak of a field of a local `struct
// diags` passed to helpers by mut went unnoticed.
#include <stdlib.h>
#include "lendle.h"

struct d { int *own seen; int n; };
void use(struct d *mut(_) d);
void init(struct d *uninit d); // (plain `struct d *` needs an initialized struct, as &mut T does)

void leaked_after_call(void) {
  struct d D;
  D.seen = malloc(4);
  use(&D);
} // expect-error: 'D.seen' leaks: owned pointer is not freed or moved before the end of its scope

void freed_after_call(void) {
  struct d D;
  D.seen = malloc(4);
  use(&D);
  free(D.seen);
}

void init_then_free(void) {
  struct d D;
  init(&D);
  use(&D);
  free(D.seen);
}
