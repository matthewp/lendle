// Storing a pointer into an element of a local pointer array (after its
// declaration) does not borrow what the pointer points to.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

// (a) element points at a local that goes out of scope
void dangling_elem(void) {
  const char *names[2] = {"a", "b"};
  {
    char tmp[8] = "tmp";
    names[0] = tmp;
  } // expect-error: 'tmp' does not live long enough
  puts(names[0]);
}

// (b) element points into an owner that is freed (an argv-style table)
void freed_elem(void) {
  char *cmd = strdup("ls");
  if (!cmd)
    return;
  char *args[3];
  args[0] = cmd;
  args[1] = NULL;
  free(cmd); // expect-error: cannot free 'cmd' because it is borrowed
  puts(args[0]);
}

// (c) returned through an element: a pointer to a local array
char *first_word(char *s) {
  char buf[8];
  char *tab[1];
  strncpy(buf, s, sizeof buf - 1);
  buf[sizeof buf - 1] = 0;
  tab[0] = buf;
  return tab[0]; // expect-error: returning a reference to local variable 'buf'
}
