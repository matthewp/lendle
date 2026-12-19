// An array inside a struct returned by value lives until the end of the
// full expression. A pointer to it is kept.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

struct name {
  char s[16];
};
struct name get_name(int id);

void show(int id) {
  const char *p;
  p = get_name(id).s; // known-gap: does not live long enough
  puts(p); // the temporary is gone
}
