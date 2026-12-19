// A local borrow of a struct (or of a pointer) is an alias of what it
// points to: a field moved or freed through it is moved or freed in the
// original, and a field stored through it is stored there too.
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

struct sb {
  char *own data;
  size_t len;
};
struct node {
  char *own name;
  struct node *own next;
};
struct list {
  struct node *own head;
};
struct lifetimes(a) view {
  const char *ref(a) p;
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

// taking a field through an alias and putting a new one back is fine
void replace_through_alias(void) {
  struct sb *b = sb_new("x");
  struct sb *a = b;
  free(a->data);
  a->data = strdup("y");
  sb_free(b);
}

void replace_in_param(struct sb *b) {
  struct sb *a = b;
  char *own old = a->data;
  a->data = strdup("y");
  free(old);
}

void rename_all(struct list *l) {
  for (struct node *n = l->head; n; n = n->next) {
    free(n->name);
    n->name = strdup("x");
  }
}

void alias_of_local(void) {
  struct sb s = {strdup("x"), 1};
  struct sb *a = &s;
  free(a->data);
  a->data = NULL;
  free(s.data);
}

char freed_through_alias(void) {
  struct sb s = {strdup("x"), 1};
  struct sb *a = &s;
  free(a->data);
  return s.data[0]; // expect-error: use of 's.data' after it was freed
}

void steal_from_param(struct sb *b) {
  struct sb *a = b;
  free(a->data);
} // expect-error: 'b->data' is moved out of a borrowed struct and not replaced before returning

void pointer_to_owner(void) {
  char *p = strdup("x");
  char *own *pp = &p;
  free(*pp);
  *pp = strdup("y");
  free(p);
}

int view_through_alias(void) {
  struct LT(view, _) v = {NULL};
  struct LT(view, _) *pv = &v;
  {
    char tmp[4] = "abc";
    pv->p = tmp;
  } // expect-error: 'tmp' does not live long enough
  return v.p[0];
}

// an unannotated pointer stored in an array element borrows (shared)
const char *table_of_local(const char *s) {
  (void)s;
  char buf[8] = "abc";
  const char *tab[2] = {NULL, NULL};
  tab[1] = buf;
  return tab[1]; // expect-error: returning a reference to local variable 'buf'
}

void table_then_free(void) {
  char *a = strdup("a");
  char *b = strdup("b");
  char *args[3];
  args[0] = a;
  args[1] = a; // several pointers into one buffer are fine
  args[2] = b;
  free(b); // expect-error: cannot free 'b' because it is borrowed
  (void)args[2];
  free(a);
}

void const_dropped(const char *s) {
  char *tab[1];
  tab[0] = (char *)s; // expect-error: cannot borrow 's' as mutable: it is a shared reference
  (void)tab;
}
