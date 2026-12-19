// h36 HOLE (fixed): when an owner is moved or freed, only its direct fields (and structs
// nested by value) are checked. A field freed one owned pointer further down is missed.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

struct inner { char *own data; };
struct outer { struct inner *own in; };

static struct outer *own outer_new(void) {
  struct outer *own o = malloc(sizeof *o);
  if (!o) exit(1);
  struct inner *own in = malloc(sizeof *in);
  if (!in) exit(1);
  in->data = strdup("payload");
  o->in = in;
  return o;
}
static void outer_free(struct outer *own o) {
  free(o->in->data);
  free(o->in);
  free(o);
}

int main(void) {
  struct outer *own o = outer_new();
  free(o->in->data); // o is now partly moved, two levels down
  outer_free(o);     // accepted; double free of o->in->data // expect-error: cannot move 'o' while 'o->in->data' is moved out
  return 0;
}
