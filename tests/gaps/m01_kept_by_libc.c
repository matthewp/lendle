// m01 FIXED (boundaries): C library functions that keep a pointer past the
// call were trusted to only borrow it. Now the table says which keep
// (setvbuf's buffer, putenv's string, pthread_create's argument), and a
// kept pointer must live for the whole program or be an owner, which
// moves in (docs/core.md, "Calls lendle can't see").
#define _GNU_SOURCE
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

static void *worker(void *arg) {
  (void)arg;
  return NULL;
}

void buffered(void) {
  char buf[BUFSIZ];
  setvbuf(stdout, buf, _IOFBF, sizeof buf); // expect-error: 'setvbuf' may keep this pointer
} // (stdout still writes into buf after the return)

void env(const char *v) {
  char *s = strdup(v);
  if (!s)
    return;
  putenv(s);
  free(s); // expect-error: use of moved value 's'
}

void spawn(pthread_t *t) {
  int counter = 0;
  pthread_create(t, 0, worker, &counter); // expect-error: 'pthread_create' may keep this pointer
}
