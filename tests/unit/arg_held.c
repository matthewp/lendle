// A borrow an argument holds lasts until the call returns, whether it is
// in a variable that dies there or a temporary: the owner can't be moved
// by the same call, or mutated by a later argument.
#include <stdio.h>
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
static const char *sb_view(const struct sb *b) { return b->data; }
static int sb_bump(struct sb *b) { b->data[0]++; return 1; }
static void show_and_free(const char *label, struct sb *own b) { puts(label); sb_free(b); }
static void show2(const char *a, const char *b) { printf("%s %s\n", a, b); }
static void show_n(const char *a, int n) { printf("%s %d\n", a, n); }
static int id(int n) { return n; }

int main(void) {
  struct sb *own a = sb_new("a");
  struct sb *own b = sb_new("b");
  // fine: views of two owners, a mutation of one while the other is viewed
  show2(sb_view(a), sb_view(b));
  show_n(sb_view(a), sb_bump(b));
  show_n(sb_view(a), id(sb_bump(b)));
  // a view of b is held while b is freed by the same call
  show_and_free(sb_view(b), b); // expect-error: cannot move out of 'b' because it is borrowed
  // a nested call two levels down mutates what an earlier argument views
  show_n(sb_view(a), id(sb_bump(a))); // expect-error: cannot borrow '*a' as mutable because it is also borrowed as shared
  // a view of another owner doesn't stop the move
  show_and_free(sb_view(a), sb_new("c"));
  sb_free(a);
  return 0;
}
