// b11 BYPASS (c01, diagnostics only): c01's fix reports two leaks at one
// `}` when they are different variables. Two leaking owned fields of the
// *same* struct still give one error: only the first field is named, and
// the next one appears after that is fixed. Nothing is silent, but a
// struct with five owned fields takes five runs to clean up.
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

struct conn {
  char *own host;
  char *own user;
  char *own path;
};

void conn_init(struct conn *uninit c) {
  c->host = strdup("h");
  c->user = strdup("u");
  c->path = strdup("p");
}

void forget_all(void) {
  struct conn c;
  conn_init(&c);
} // expect-error: 'c.host' leaks // expect-error: 'c.user' leaks // expect-error: 'c.path' leaks

void forget_two(void) {
  struct conn c;
  conn_init(&c);
  free(c.host);
} // expect-error: 'c.user' leaks // expect-error: 'c.path' leaks

int main(void) {
  forget_all();
  forget_two();
  return 0;
}
