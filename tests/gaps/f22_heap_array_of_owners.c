// f22 FIXED (all known-fp markers removed): owners in elements reached
// through a pointer used as an array are a summary place with weak,
// index-insensitive updates (docs/core.md, "Elements of many"), so push,
// swap-remove, the destructor loop and clear are clean, while freeing an
// array none of whose owners were ever released is still a leak.
//
// f22 FALSE POSITIVE (the correct side of h73): every dynamic array of
// owners, or of structs holding owners, is rejected.
//
// A growable array through a pointer (`struct item *own items; size_t
// n, cap;`, or `char *own *own v`) is how C holds a variable number of
// owners. lendle tracks `items[i].name` for every i as ONE owned place
// (h73), so the ordinary loops are errors:
//   * the second `v->items[v->n].name = strdup(..)` "leaks the owned
//     pointer it held";
//   * the destructor's loop is a "double free" on its second turn, and
//     the free of the block "leaks 'v->items->name'";
//   * a swap-remove reads a "freed" element;
//   * the same for `char *own *own v` and `v[i]`, and for a walking
//     pointer (`for (p = a; p < end; p++) free(p->name);`).
// f19 fixed exactly this for array types (`char *own t[2]`) by giving
// elements no state; the pointer spelling was left out. The README says
// `char *own *own` "isn't tracked per element", which reads as accepted.
// There is no annotation that makes these pass: `unsafe` around each
// loop is the only way, in what is the most common container in C.
//
// Rust: Vec<Item> / Vec<String>, accepted (f22_heap_array_of_owners.rs).
// Matrix: `array_owners_ok__*` covers a local array, an array field, a
// flexible array member and an initializer list. Missing: a heap block
// through an owned pointer (local, field, parameter), built with
// malloc/calloc/realloc, walked by index and by pointer.
// Cause: as h73 (tool/Frontend.cpp lowers `p[i]` on a pointer to
// PK_DEREF; struct place.loose is set only under PK_INDEX of an array
// type: core/analyze.c:402-407).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

// (not a bounds test: its indexing and pointer arithmetic go unchecked)
#pragma lendle no_bounds

struct item {
  char *own name;
  int qty;
};
struct vec {
  struct item *own items;
  size_t n, cap;
};

static int vec_push(struct vec *v, const char *name, int qty) {
  if (v->n == v->cap) {
    size_t nc = v->cap ? v->cap * 2 : 4;
    struct item *own t = realloc(v->items, nc * sizeof *t);
    if (!t)
      return -1;
    v->items = t;
    v->cap = nc;
  }
  v->items[v->n].name = strdup(name);
  v->items[v->n].qty = qty;
  v->n++;
  return 0;
}

static void vec_swap_remove(struct vec *v, size_t i) {
  free(v->items[i].name);
  v->items[i] = v->items[--v->n];
}

static void vec_free(struct vec *drop v) {
  for (size_t i = 0; i < v->n; i++)
    free(v->items[i].name);
  free(v->items);
}

// the same with a fixed count and a walking pointer
static struct item *own items_new(size_t n) {
  struct item *own a = calloc(n, sizeof *a);
  if (!a)
    return NULL;
  for (size_t i = 0; i < n; i++) {
    a[i].name = strdup("x");
    a[i].qty = (int)i;
  }
  return a;
}
static void items_free(struct item *own a, size_t n) {
  for (struct item *p = a; p < a + n; p++)
    free(p->name);
  free(a);
}

// an array of owned strings
static char *own *own strs_new(size_t n) {
  char *own *own v = calloc(n, sizeof *v);
  if (!v)
    return NULL;
  for (size_t i = 0; i < n; i++)
    v[i] = strdup("s");
  return v;
}
static void strs_free(char *own *own v, size_t n) {
  for (size_t i = 0; i < n; i++)
    free(v[i]);
  free(v);
}

int main(void) {
  struct vec v = {0};
  vec_push(&v, "apples", 3);
  vec_push(&v, "pears", 5);
  vec_push(&v, "plums", 7);
  vec_swap_remove(&v, 0);
  for (size_t i = 0; i < v.n; i++)
    printf("%s x%d\n", v.items[i].name, v.items[i].qty);
  vec_free(&v);
  struct item *own a = items_new(3);
  if (a)
    items_free(a, 3);
  char *own *own s = strs_new(3);
  if (s)
    strs_free(s, 3);
  return 0;
}
