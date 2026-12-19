// ref(static) parameters, fields and variables take only borrows that live
// forever: string literals, globals, and 'static borrows passed in.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

struct plugin { const char *ref(static) name; };
static const char gname[] = "global";

static void set_name(struct plugin *p, const char *ref(static) name) { p->name = name; }
static void pass_on(struct plugin *p, const char *ref(static) name) { set_name(p, name); }
static const char *ref(static) pick(int k) { return k ? "one" : "two"; }

int main(int argc, char **argv) {
  (void)argv;
  struct plugin p = {"none"};
  set_name(&p, "literal");
  set_name(&p, gname);
  pass_on(&p, pick(argc));
  p.name = pick(0);
  const char *ref(static) s = "x";
  s = gname;
  char *own heap = strdup("heap");
  set_name(&p, heap); // expect-error: borrows data owned by 'heap'
  char local[8] = "local";
  p.name = local; // expect-error: borrows local variable 'local'
  s = local; // expect-error: borrows local variable 'local'
  struct plugin q = {local}; // expect-error: borrows local variable 'local'
  puts(s);
  puts(q.name);
  free(heap);
  return 0;
}
