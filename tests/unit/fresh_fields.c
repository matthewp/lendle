// A struct fresh from malloc has no owned fields yet, so freeing it right
// away is fine. Once a field has been stored, freeing the struct leaks it,
// even on paths that join with "nothing stored". Found while making
// lendle's C core check itself: the old shortcut skipped the field check
// for any malloc'd struct, so a forgotten free(D->seen) went unnoticed.
#include <stdlib.h>
#include "lendle.h"
#pragma lendle checked

struct d { int *own seen; int n; };
void use(struct d *mut(_) d);

void nothing_stored(void) {
  struct d *own D = malloc(sizeof *D);
  free(D);
}

void stored_then_freed(void) {
  struct d *own D = malloc(sizeof *D);
  if (!D) exit(1);
  D->seen = malloc(4);
  free(D); // expect-error: freeing 'D' leaks 'D->seen', which it owns
}

void stored_in_loop(int k) {
  struct d *own D = malloc(sizeof *D);
  if (!D) exit(1);
  D->seen = NULL;
  for (int i = 0; i < k; i++)
    use(D);
  free(D); // expect-error: freeing 'D' leaks 'D->seen', which it owns
}

void freed_properly(int k) {
  struct d *own D = malloc(sizeof *D);
  if (!D) exit(1);
  D->seen = NULL;
  for (int i = 0; i < k; i++)
    use(D);
  free(D->seen);
  free(D);
}
