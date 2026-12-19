// b08 BYPASS (h26, leak only): an owned call result used up by an operator is
// reported for pointers (strdup(s)[0]) but not for a struct returned by value.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

struct str { char *own p; size_t n; };

static struct str str_from(const char *s) {
  struct str r = {strdup(s), strlen(s)};
  return r;
}
static void show(const struct str *s) { puts(s->p); }

int main(void) {
  puts(str_from("leaked").p);              // (a) the struct is dropped, its buffer leaks // known-gap: str_from
  size_t n = str_from("leaked too").n;     // (b) // known-gap: str_from
  show(&(struct str){strdup("and this"), 8}); // (c) a compound literal's owned field // known-gap: leaks
  return (int)n * 0;
}
