// An owned call result used by an operator (indexed, dereferenced,
// compared, its field read) is neither kept nor freed, and not reported.
// (malloc(3); as a statement and strlen(strdup(s)) are reported.)
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

struct sb {
  char *own data;
  size_t len;
};
struct sb *own sb_new(const char *s);

int first_char(const char *s) { return strdup(s)[0]; } // leaks the copy // expect-error: owned pointer returned by 'strdup' is discarded (leak)

int alloc_works(void) {
  if (malloc(16) == NULL) // leaks 16 bytes when it works // expect-error: owned pointer returned by 'malloc' is discarded (leak)
    return 0;
  return 1;
}

size_t len_of_new(const char *s) { return sb_new(s)->len; } // leaks the sb // expect-error: owned pointer returned by 'sb_new' is discarded (leak)
