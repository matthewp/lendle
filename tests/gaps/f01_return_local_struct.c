// FALSE POSITIVE: returning a local struct value that has an owned field
// is reported as a leak of the field. (Returning a compound literal works.)
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

struct str {
  char *own p;
  size_t n;
};

struct str str_new(const char *s) {
  struct str r = {strdup(s), strlen(s)};
  return r; // error: 'r.p' leaks // known-fp: 'r.p' leaks
}
