// A function converted to a function pointer type must take and return
// owned, shared and mutable pointers as the type says.
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

struct sb { char *own data; };

static struct sb *own sb_new(const char *s) {
  struct sb *own b = malloc(sizeof *b);
  if (!b) exit(1);
  b->data = strdup(s);
  return b;
}
static void sb_free(struct sb *own b) { free(b->data); free(b); }
static void sb_touch(struct sb *b) { b->data[0] = 'X'; }
static size_t sb_len(const struct sb *b) { return strlen(b->data); }
static int cmp(const void *a, const void *b) { return *(const int *)a - *(const int *)b; }

typedef void (*dtor)(void *own);
static void item_free(void *own p) { free(p); }
struct vt { void (*close)(struct sb *own); size_t (*len)(const struct sb *); };

int main(void) {
  // matching types
  void (*fr)(struct sb *own) = sb_free;
  size_t (*ln)(const struct sb *) = sb_len;
  struct sb *own (*mk)(const char *) = sb_new;
  dtor d = item_free;
  struct vt vt = {sb_free, sb_len};
  int xs[3] = {3, 1, 2};
  qsort(xs, 3, sizeof xs[0], cmp);
  // mismatches
  void (*t)(struct sb *ref(_)) = sb_touch; // expect-error: parameter 1 is a mutable borrow in the function but a shared borrow in the pointer type
  struct sb *(*mk2)(const char *) = sb_new; // expect-error: it returns 'own' but the pointer type returns a shared borrow
  dtor d2 = (dtor)sb_touch; // expect-error: parameter 1 is a mutable borrow in the function but 'own' in the pointer type
  void (*g)(void *) = (void (*)(void *))item_free; // expect-error: parameter 1 is 'own' in the function but a mutable borrow
  unsafe {
    void (*h)(void *) = (void (*)(void *))item_free;
    (void)h;
  }
  (void)t; (void)mk2; (void)d2; (void)g;
  struct sb *own b = mk("hi");
  (void)ln(b);
  (void)vt.len(b);
  fr(b);
  d(malloc(4));
  return 0;
}
