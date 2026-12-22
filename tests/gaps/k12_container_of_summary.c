// k12 FIXED: container_of arithmetic (a pointer offset, then cast to a
// pointer to another struct) is one pointer, not an array element, and
// `unsafe struct item *own it = container_of(...)` gives a checked owner.
//
// k12 KNOWN (silent; inside h73's "summaries are index-insensitive by
// design", reported because every intrusive structure hits it): what
// container_of returns is taken for a pointer used as an array, so the
// item it points to is a summary place with no double-free or
// use-after-free check.
//
// container_of is pointer arithmetic: (type *)((char *)ptr -
// offsetof(type, member)). "A pointer the function uses as an array
// (indexed ..., stepped, offset, or copied to or from such a pointer)
// points to many elements" (docs/core.md, "Elements of many"), and the
// item is printed `it[]`. After the one unsafe statement that makes the
// borrow, checked code may then
//   (a) free a field twice (and put it back once): silent;
//   (b) take the item as an owner and free one of its fields twice;
//   (c) for contrast: a borrow made straight from a raw item pointer is
//       a single place, and the same double free is an error (r30).
// With intrusive lists every item is reached through container_of, so
// the "checked from there on" part of the raw model checks leaks and the
// put-back duty there, and not the frees.
//
// Rust: `let it: &mut Item = unsafe { &mut *container_of!(p, Item, link) };`
// is an ordinary reference; a second `drop(it.data)` is E0382 / E0507.
// Listed: tests/gaps/README.md, h73 (a, d) "a slot freed and another
// refilled through a pointer used as an array; summaries are
// index-insensitive by design". What is new is that an offset of a
// DIFFERENT type (char * arithmetic, cast back to the struct) counts as
// "used as an array" of that struct.
// Cause: core/analyze.c find_array_ptrs(): a pointer "offset, or copied
// to or from such a pointer" is `many`, closed over copies and casts; the
// `(char *)p - k` inside container_of makes its result one. A byte offset
// that is cast to another struct type afterwards names one object, not an
// element.
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include "lendle.h"

struct link {
  struct link *raw next, *raw prev;
};
struct item {
  int *own data;
  struct link link;
};
#define container_of(ptr, type, member) ((type *)((char *)(ptr) - offsetof(type, member)))

static struct item *own item_new(void) {
  struct item *own it = malloc(sizeof *it);
  if (!it)
    exit(1);
  it->data = malloc(sizeof(int));
  it->link.next = it->link.prev = NULL;
  return it;
}

// (a) a borrow of the item
static void reset_twice(struct link *raw p) {
  unsafe struct item *mut(_) it = container_of(p, struct item, link);
  free(it->data);
  free(it->data); // expect-error: double free of 'it->data'
  it->data = NULL;
}

// (b) the item taken as an owner
static void destroy_twice(struct link *raw p) {
  unsafe struct item *own it = container_of(p, struct item, link);
  free(it->data);
  free(it->data); // expect-error: double free of 'it->data'
  free(it);
}

// (c) the same from a raw item pointer: one place, checked
static void reset_twice_direct(struct item *raw r) {
  unsafe struct item *mut(_) it = r;
  free(it->data);
  free(it->data); // expect-error: double free of 'it->data'
  it->data = NULL;
}

// The item is owned through its link from here on (Rust: Box::into_raw
// and Box::from_raw). There is no checked way to say that: see f30.
unsafe static struct link *raw item_into_link(struct item *own it) { return &it->link; }
unsafe static struct item *own item_from_link(struct link *raw p) {
  return container_of(p, struct item, link);
}

int main(int argc, char **argv) {
  (void)argv;
  struct link *raw p = item_into_link(item_new());
  if (argc == 2) {
    destroy_twice(p);
    return 0;
  }
  struct item *own it = item_from_link(p);
  if (argc == 1)
    reset_twice(p);
  else
    reset_twice_direct(it);
  free(it->data);
  free(it);
  return 0;
}
