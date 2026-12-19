// A struct returned by value that owns pointers is dropped where it is
// used up by `.`: its other owned fields leak, and an owned field taken
// out of it must be freed by whoever takes it.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

struct str { char *own p; size_t n; };
struct pair { char *own a; char *own b; };

static struct str str_from(const char *s) {
  struct str r = {strdup(s), strlen(s)};
  return r;
}
static struct pair pair_of(const char *x, const char *y) {
  struct pair r = {strdup(x), strdup(y)};
  return r;
}

int main(void) {
  char *own s = str_from("kept").p; // moved out: fine
  free(s);
  puts(str_from("x").p); // expect-error: owned pointer returned by 'str_from' is only borrowed
  size_t n = str_from("y").n; // expect-error: owned pointer returned by 'str_from' is discarded
  char *own a = pair_of("a", "b").a; // expect-error: owned pointer returned by 'pair_of' is discarded
  free(a);
  struct str whole = str_from("whole");
  free(whole.p);
  return (int)n * 0;
}
