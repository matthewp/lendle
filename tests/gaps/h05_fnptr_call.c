// Calls through a function pointer ignore the pointee's signature: the
// arguments are read-only borrows for the call and the result carries nothing.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

// (not a bounds test: its indexing and pointer arithmetic go unchecked)
#pragma lendle no_bounds

struct sb {
  char *own data;
  size_t len;
};

struct sb *own sb_new(const char *s) {
  struct sb *b = malloc(sizeof *b);
  if (!b)
    exit(1);
  b->data = strdup(s);
  b->len = strlen(s);
  return b;
}
void sb_free(struct sb *own b) {
  free(b->data);
  free(b);
}
char *sb_data(struct sb *b) { return b->data; }
void upcase(char *s) {
  for (; *s; s++)
    if (*s >= 'a' && *s <= 'z')
      *s = (char)(*s - 32);
}

// (a) a destructor called through a pointer does not consume its argument
void double_free_via_fnptr(void) {
  void (*del)(struct sb *own) = sb_free;
  struct sb *b = sb_new("x");
  del(b);
  sb_free(b); // double free // expect-error: use of moved value 'b'
}

// (b) the result of an indirect call does not borrow from the argument
void dangling_result(void) {
  char *(*get)(struct sb *) = sb_data;
  struct sb *b = sb_new("x");
  char *d = get(b);
  sb_free(b); // expect-error: cannot move out of 'b' because it is borrowed
  puts(d); // use after free
}

// (c) a mutating callback runs while a shared borrow is alive
void mutate_while_shared(void (*f)(char *)) {
  char buf[8] = "abc";
  const char *r = buf;
  f(buf); // expect-error: cannot borrow 'buf' as mutable because it is also borrowed as shared
  puts(r);
}

// (d) an allocator called through a pointer: nothing owns the result
void leak_via_fnptr(void *(*alloc)(size_t)) {
  char *p = alloc(16);
  if (p)
    p[0] = 0;
} // leak // known-gap: 'p' leaks
