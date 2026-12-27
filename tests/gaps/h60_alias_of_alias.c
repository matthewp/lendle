// h60 FIXED: an alias of an alias (and **, &v.f) names the same place:
// ownership state is kept on the place it names. A pointer kept in a
// table or a struct field is followed as an alias too (docs/core.md,
// "Pointers kept in fields and elements"), so (h) is caught where the
// moved field is used.
//
// (as found:)
// h60 HOLE: a second local alias of the same place. A free or move through
// an exact alias (`struct conn *cur = &c; free(cur->host);`) is carried
// over to the original, and using the original afterwards is an error. But
// when the alias was itself copied from another alias (`prev = cur`), or is
// reached through one more pointer (`**ppp`, `(*pp)->host`, a table of
// pointers), the free is recorded for one of the names only: the other
// name still sees a live owner, so a second free, a read, or a drop is
// accepted, and nothing is reported as leaked either.
// Rust: `drop(prev.host)` through a `&mut Conn` is E0507 (cannot move out
// of a mutable reference), whatever name the reference has.
// Matrix: no row reaches a place through a local alias at all (the
// contexts are local, field, nested, heap, param, own param, out, global,
// element). Missing column: "through an alias" (exact, copied, `**`).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

// (not a bounds test: its indexing and pointer arithmetic go unchecked)
#pragma lendle no_bounds

struct conn {
  char *own host;
  int port;
};
void conn_init(struct conn *uninit c, const char *host);
void conn_close(struct conn *drop c);

// (a) a cursor copied from a cursor, both to a local struct
static void two_cursors(void) {
  struct conn c;
  conn_init(&c, "a.example");
  struct conn *cur = &c;
  struct conn *prev = cur; // a second alias of c
  free(prev->host);        // frees c.host
  puts(cur->host);         // use after free // expect-error: after it was freed
  free(cur->host);         // double free // expect-error: double free
}

// (b) the same on the heap
static void two_cursors_heap(void) {
  struct conn *own c = malloc(sizeof *c);
  if (!c)
    return;
  conn_init(c, "b.example");
  struct conn *cur = c;
  struct conn *prev = cur;
  free(prev->host);
  free(cur->host); // double free // expect-error: double free
  free(c);
}

// (c) the same through a parameter: the caller keeps a freed field
static void two_cursors_param(struct conn *c) {
  struct conn *cur = c;
  struct conn *prev = cur;
  free(prev->host);
  free(cur->host); // double free // expect-error: double free
  cur->host = NULL;
}

// (d) two pointers to one owner
static void two_slots(void) {
  char *own p = strdup("d");
  char *own *pp = &p;
  char *own *qq = pp;
  free(*qq);
  free(*pp); // double free // expect-error: double free
  p = NULL;
}

// (e) a pointer to a pointer to the owner
static void three_levels(void) {
  char *own p = strdup("e");
  char *own *pp = &p;
  char *own **ppp = &pp;
  free(**ppp);
  free(p); // double free // expect-error: double free of 'p'
}

// (f) a pointer to the alias
static void alias_slot(void) {
  struct conn c;
  conn_init(&c, "f.example");
  struct conn *cur = &c;
  struct conn **pcur = &cur;
  free((*pcur)->host);
  free(c.host); // double free // expect-error: double free
}

// (g) a destructor called through the pointer to the alias
static void drop_through_slot(void) {
  struct conn c;
  conn_init(&c, "g.example");
  struct conn *cur = &c;
  struct conn **pcur = &cur;
  conn_close(*pcur);
  free(c.host); // double free // expect-error: use of moved value 'c.host'
}

// (h) a table of pointers to local structs
static void drop_through_table(int n) {
  struct conn a, b;
  conn_init(&a, "h.example");
  conn_init(&b, "i.example");
  struct conn *t[2] = {&a, &b};
  conn_close(t[n & 1]);
  // one of these is a double free: the drop went through an element that
  // may be either, so both count as moved (Rust rejects the drop itself)
  free(a.host); // expect-error: use of moved value 'a.host'
  free(b.host); // expect-error: use of moved value 'b.host'
} // expect-error: 't[]->host' is moved out of a borrowed struct and not replaced before 't' changes or goes out of scope

int main(int argc, char **argv) {
  (void)argv;
  switch (argc) {
  case 1: two_cursors(); break;
  case 2: two_cursors_heap(); break;
  case 3: {
    struct conn c;
    conn_init(&c, "c.example");
    two_cursors_param(&c);
    conn_close(&c);
    break;
  }
  case 4: two_slots(); break;
  case 5: three_levels(); break;
  case 6: alias_slot(); break;
  case 7: drop_through_slot(); break;
  default: drop_through_table(argc); break;
  }
  return 0;
}

void conn_init(struct conn *uninit c, const char *host) {
  c->host = strdup(host);
  c->port = 80;
}
void conn_close(struct conn *drop c) { free(c->host); }
