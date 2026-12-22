// f30 FIXED: a cast of an owner to a raw type (`(T *raw)it`, as
// Box::into_raw) gives it up. (a) and (c), which store an owner into a
// raw link without the cast, still leak, as in Rust without into_raw.
//
// f30 FALSE POSITIVE (ergonomics of the raw model): there is no checked
// way to hand an owner over to a structure that holds it through raw
// links only (Rust's Box::into_raw), or to take it back (Box::from_raw).
//
// docs/core.md: "an owner copied into a raw field stays owned where it
// was (and leaks there if it isn't freed)". That is the right default for
// a doubly linked list, where `next` owns and `prev` is the extra link.
// In an intrusive list, an LRU order, a graph or a tree whose every link
// is raw, the raw link IS the ownership, and correct code is refused:
//   (a) insert: the new item is linked in and the function returns:
//       "'it' leaks".
//   (b) the ways round, each wider than one statement on a raw pointer:
//       - an `unsafe` helper function that takes `own` and returns `raw`
//         (into_raw below): works, one per item type;
//       - `unsafe return 0;`: quiets the leak because it is reported at
//         the return, along with anything else reported there (d05);
//       - declaring the item raw from malloc on: then every field
//         initialization is unsafe and nothing about it is checked.
//   `unsafe r->first = it;` does not move `it` (a raw store moves
//   nothing, in unsafe code too).
// Taking an item back for freeing is one unsafe declaration
// (`unsafe struct item *own it = p;`), which is fine.
//
// Rust: `let p: *mut Item = Box::into_raw(it);` is safe code, one call.
// The twin compiles.
// Matrix: raw_* checks that a raw store "moves nothing" and "has no
// duties". Missing: a row for giving an owner up to raw on purpose,
// because there is no primitive for it.
// A possible primitive: a cast, `(T *raw)x` of an owner as an expression
// statement or initializer inside `unsafe`, read as a move; or a
// `forget`-style marker in lendle.h.
#include <stdio.h>
#include <stdlib.h>
#include "lendle.h"

struct item {
  struct item *raw next; // the registry keeps its items through these
  int value;
};
struct registry {
  struct item *raw first;
};

// (a) a plain store copies: the owner stays owned where it was, as for a
// back link (by design: `n->prev = p` must not take p), so this leaks
static int reg_add(struct registry *r, int v) {
  struct item *own it = malloc(sizeof *it);
  if (!it)
    return -1;
  it->value = v;
  it->next = r->first;
  r->first = it;
  return 0; // expect-error: 'it' leaks
}

// (d) the fix: an explicit cast to raw gives the owner up (into_raw)
static int reg_add_cast(struct registry *r, int v) {
  struct item *own it = malloc(sizeof *it);
  if (!it)
    return -1;
  it->value = v;
  it->next = r->first;
  r->first = (struct item *raw)it;
  return 0;
}

// ...and it is a move: the owner can't be used after it
int reg_add_cast_then_free(struct registry *r, int v) {
  struct item *own it = malloc(sizeof *it);
  if (!it)
    return -1;
  it->value = v;
  it->next = r->first;
  r->first = (struct item *raw)it;
  free(it); // expect-error: use of moved value 'it'
  return 0;
}

// (b) the way round that keeps the fields checked: an unsafe helper
unsafe static struct item *raw into_raw(struct item *own it) { return it; }
static int reg_add_helper(struct registry *r, int v) {
  struct item *own it = malloc(sizeof *it);
  if (!it)
    return -1;
  it->value = v;
  it->next = r->first;
  r->first = into_raw(it);
  return 0;
}

// an unsafe store doesn't move the owner either: unsafe changes what is
// allowed, not what a statement does
static int reg_add_unsafe_store(struct registry *r, int v) {
  struct item *own it = malloc(sizeof *it);
  if (!it)
    return -1;
  it->value = v;
  it->next = r->first;
  unsafe r->first = it;
  return 0; // expect-error: 'it' leaks
}

// taking them back is one unsafe declaration each
static void reg_clear(struct registry *r) {
  struct item *raw p = r->first;
  while (p) {
    unsafe struct item *own it = p;
    p = it->next;
    free(it);
  }
  r->first = NULL;
}

int main(void) {
  struct registry r = {NULL};
  reg_add(&r, 1);
  reg_add_helper(&r, 2);
  reg_add_unsafe_store(&r, 3);
  reg_add_cast(&r, 4);
  int s = 0;
  for (struct item *raw p = r.first; p;) {
    unsafe {
      s += p->value;
      p = p->next;
    }
  }
  reg_clear(&r);
  printf("%d\n", s);
  return 0;
}
