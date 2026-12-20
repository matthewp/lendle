// h48 HOLE: `T *own on_ok p` ("taken only on success"): on a return that
// fails the callee is checked not to have freed or moved p itself, but not
// p's owned fields. The caller keeps the struct with a dangling field and
// frees it again. (For a plain `T *own p` the partial free is caught, as a
// leak of p; and for `T *clear on_err` / `T *drop on_ok` the fields are
// checked on the other outcome.) The same goes for on_err.
// Rust: fn give(b: Box<Msg>) -> Result<(), Box<Msg>>: handing b back after
// dropping b.text is a use of a partially moved value.
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

struct msg {
  char *own text;
  int prio;
};

struct queue {
  struct msg *own slot; // room for one
};

// takes m only when it is queued
ok_if(true) bool enqueue(struct queue *q, struct msg *own on_ok m) {
  free(m->text); // "normalise" the text first
  m->text = NULL;
  m->text = strdup("normalised");
  if (!m->text)
    return false;
  if (q->slot) {
    free(m->text);
    return false; // m->text dangles, and the caller keeps m // expect-error: 'm->text' is moved out
  }
  q->slot = m;
  return true;
}

void send(struct queue *q, const char *text) {
  struct msg *own m = malloc(sizeof *m);
  if (!m)
    return;
  m->text = strdup(text);
  m->prio = 0;
  if (!enqueue(q, m)) {
    free(m->text); // double free on the queue-full path
    free(m);
  }
}

int main(void) {
  struct queue q = {NULL};
  send(&q, "one");
  send(&q, "two");
  if (q.slot) {
    free(q.slot->text);
    free(q.slot);
  }
  return 0;
}
