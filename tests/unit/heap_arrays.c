// Elements of many (docs/core.md): a pointer used as an array (indexed
// with anything but the constant 0, stepped, offset, or copied to or from
// one that is) points to one summary place for every element, like an
// array of more than one. Owners there have a weak state: lendle can't
// tell indexes apart, so a store may fill a fresh slot (push) and a free
// may be one of a loop's (the destructor). What it still checks: a field
// freed through a borrowed base and never refilled (the put-back duty),
// moving out from behind a shared pointer, and the block freed (or left)
// with owners none of which was ever released (h73, f22).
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

// Vec<Item>::push, swap_remove, drop, clear, pop, insert: accepted
int vec_push(struct vec *v, const char *name, int qty) {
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
void vec_swap_remove(struct vec *v, size_t i) {
  free(v->items[i].name);
  v->items[i] = v->items[--v->n];
}
void vec_free(struct vec *drop v) {
  for (size_t i = 0; i < v->n; i++)
    free(v->items[i].name);
  free(v->items);
}
void vec_clear(struct vec *v) {
  for (size_t i = 0; i < v->n; i++)
    free(v->items[i].name);
  free(v->items);
  v->items = NULL;
  v->n = v->cap = 0;
}
char *own vec_pop(struct vec *v) {
  if (!v->n)
    return NULL;
  char *own s = v->items[--v->n].name;
  v->items[v->n].name = NULL;
  return s;
}
int vec_insert(struct vec *v, size_t at, char *own name) {
  if (v->n == v->cap) {
    free(name);
    return -1;
  }
  memmove(&v->items[at + 1], &v->items[at], (v->n - at) * sizeof *v->items);
  v->items[at].name = name;
  v->n++;
  return 0;
}

// a field freed through a borrowed base and not refilled
void names_free(struct vec *v) {
  for (size_t i = 0; i < v->n; i++)
    free(v->items[i].name);
} // expect-error: 'v->items[].name' is moved out of a borrowed struct and not replaced
void names_free_ok(struct vec *v) {
  for (size_t i = 0; i < v->n; i++) {
    free(v->items[i].name);
    v->items[i].name = NULL;
  }
}
char *own vec_pop_bad(struct vec *v) {
  if (!v->n)
    return NULL;
  char *own s = v->items[--v->n].name;
  return s; // expect-error: 'v->items[].name' is moved out of a borrowed struct and not replaced
}
// moved out from behind a shared pointer
char *own first(const struct item *a, size_t i) {
  return a[i].name; // expect-error: cannot move out of 'a[].name', which is behind a shared reference
}

// arrays built by index and by pointer, freed by a loop: accepted
struct item *own items_new(size_t n) {
  struct item *own a = calloc(n, sizeof *a);
  if (!a)
    return NULL;
  for (size_t i = 0; i < n; i++) {
    a[i].name = strdup("x");
    a[i].qty = (int)i;
  }
  return a;
}
void items_free(struct item *own a, size_t n) {
  for (struct item *p = a; p < a + n; p++)
    free(p->name);
  free(a);
}
void items_free2(struct item *own a, size_t n) {
  for (struct item *p = a; p < a + n; p = p + 1)
    free(p->name);
  free(a);
}
char *own *own strs_new(size_t n) {
  char *own *own v = calloc(n, sizeof *v);
  if (!v)
    return NULL;
  for (size_t i = 0; i < n; i++)
    v[i] = strdup("s");
  return v;
}
void strs_free(char *own *own v, size_t n) {
  for (size_t i = 0; i < n; i++) {
    free(v[i]);
    v[i] = NULL;
  }
  free(v);
}

// none of the owners ever released
void items_leak(size_t n) {
  struct item *own a = items_new(n);
  if (!a)
    return;
  a[1].qty = 2;
  free(a); // expect-error: freeing 'a' leaks 'a[].name', which it owns
}
void strs_leak(size_t n) {
  char *own *own v = strs_new(n);
  if (!v)
    return;
  v[n - 1][0] = 'x';
  free(v); // expect-error: freeing 'v' leaks 'v[]', which it owns
}
void local_leak(void) {
  char *own t[4];
  for (int i = 0; i < 4; i++)
    t[i] = strdup("x");
} // expect-error: 't[]' leaks
void local_ok(void) {
  char *own t[4];
  for (int i = 0; i < 4; i++)
    t[i] = strdup("x");
  for (int i = 0; i < 4; i++)
    free(t[i]);
}

// borrows kept in many elements: one entry that only grows
struct h {
  char *own s;
};
struct lifetimes(a) hold {
  struct h *mut(a) h;
};
void h_drop(struct h *drop p);
void two_holders(void) {
  struct h v, u;
  v.s = strdup("v");
  u.s = strdup("u");
  struct hold *own ws = calloc(2, sizeof *ws);
  if (!ws)
    exit(1);
  ws[0].h = &v;
  ws[1].h = &u;
  h_drop(ws[0].h);
  free(ws); // expect-error: 'ws[].h->s' is moved out of a borrowed struct and not replaced before 'ws' changes
  free(v.s); // expect-error: use of moved value 'v.s'
} // (u.s leaks too: a drop through one of two moves each)
struct lifetimes(a) view {
  const char *ref(a) s;
};
lifetimes(a) void views(struct LT(view, a) *vs, size_t n, const char *ref(a) s) {
  for (size_t i = 0; i < n; i++)
    vs[i].s = s;
}
void views_bad(struct view *vs, size_t n) {
  char buf[8] = "x";
  for (size_t i = 0; i < n; i++)
    vs[i].s = buf; // expect-error: storing a reference to local variable 'buf' where the caller can see it
}

// an uninit parameter used as an array: its contract is about one object
void init_second(struct h *uninit p) {
  p[1].s = NULL; // expect-error: [repointed-param]
}

// the struct hack: a trailing one-element array allocated longer
struct argv1 {
  size_t n;
  char *own items[1];
};
void argv_clear(struct argv1 *v) {
  for (size_t i = 0; i < v->n; i++)
    free(v->items[i]);
} // expect-error: 'v->items[]' is moved out of a borrowed struct and not replaced
void argv_clear_ok(struct argv1 *v) {
  for (size_t i = 0; i < v->n; i++) {
    free(v->items[i]);
    v->items[i] = NULL;
  }
}
