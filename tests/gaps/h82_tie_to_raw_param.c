// h82 FIXED: a tie to a raw parameter is an error ([annotation-arg]): "a
// raw pointer: it lends nothing to borrow from".
//
// h82 HOLE (silent; a bug in existing logic): `ref(p)` / `mut(p)` naming a
// RAW parameter is accepted and means nothing. The result carries no
// loan, so the caller may free the node and keep using the "tied"
// pointer.
//
// docs/core.md, "Borrows tied to a parameter": `T *ref(p) x` borrows from
// what parameter p points to, and "what can't be said is an error in the
// declaration (TieBad, [annotation-arg])". A raw parameter "lends nothing
// ... is no input to the result's elided lifetime", so a tie to one can't
// be said. It is not refused. The declaration reads as a promise to the
// caller ("the key lives as long as the node you passed") that nothing
// keeps:
//   (a) a getter:  const char *ref(n) node_key(struct node *raw n);
//       k = node_key(n); free the node; use k: accepted.
//   (b) the same tie on a parameter: `const char *ref(n) k` next to
//       `struct node *raw n`.
//   (c) for contrast, the same getter with a borrowed n is checked.
// Without the tie, (a) is refused at the declaration ("cannot infer what
// the pointer returned ... points to: it has no pointer parameter to
// borrow from"), which is the right answer; the tie turns that off.
//
// Rust: no direct twin, since a lifetime can't be named after a raw
// pointer. The closest is `fn node_key<'a>(n: *const Node) -> &'a str`:
// an unbounded lifetime the caller picks, which rustc accepts and Rust's
// own docs call out as a hazard. The honest signatures are
// `fn node_key(n: &Node) -> &str` (twin below: E0505) or a raw result.
// Matrix: tie_* puts the tied-to parameter's buffer "in each place kind"
// with the parameter a borrow or `own`. Missing: the KIND of the
// parameter a tie names (borrow, own, raw, non-pointer, uninit/drop).
// Cause: core/check.c param_lt(): the tied-to parameter is refused only
// when it isn't a pointer (TE_NOT_PTR). For any pointer that isn't `own`
// its lifetime `a.lt` is the tie; a raw parameter's is LT_NONE, which the
// rest of build_sig() reads as "no loan".
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

struct node {
  struct node *raw prev;
  char *own key;
};

static struct node *own node_new(const char *k) {
  struct node *own n = malloc(sizeof *n);
  if (!n)
    exit(1);
  n->prev = NULL;
  n->key = strdup(k);
  return n;
}
static void node_free(struct node *own n) {
  free(n->key);
  free(n);
}

// (a) a result tied to a raw parameter
static const char *ref(n) node_key(struct node *raw n) { // expect-error: which is a raw pointer: it lends nothing to borrow from
  unsafe return n->key;
}
// (b) a parameter tied to a raw parameter
static size_t key_len(struct node *raw n, const char *ref(n) k) { // expect-error: which is a raw pointer: it lends nothing to borrow from
  (void)n;
  return strlen(k);
}
// (c) the same getter over a borrow
static const char *ref(n) node_key_b(const struct node *n) { return n->key; }

static size_t stale_key(const char *k) {
  struct node *own n = node_new(k);
  const char *key = node_key(n);
  node_free(n);
  return key_len(NULL, key); // use after free, in checked code
}

static size_t stale_key_checked(const char *k) {
  struct node *own n = node_new(k);
  const char *key = node_key_b(n);
  node_free(n); // expect-error: cannot move out of 'n' because it is borrowed
  return strlen(key);
}

int main(int argc, char **argv) {
  size_t r = argc == 1 ? stale_key(argv[0]) : stale_key_checked(argv[0]);
  printf("%zu\n", r);
  return 0;
}
