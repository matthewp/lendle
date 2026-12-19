#include "arena.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#pragma bc checked

enum { CHUNK_MIN = 64 * 1024 };

struct arena *own arena_new(void) {
  struct arena *own a = malloc(sizeof *a);
  if (!a) {
    fputs("bc-check: out of memory\n", stderr);
    exit(1);
  }
  a->top = NULL;
  return a;
}

void arena_free(struct arena *own a) {
  while (a->top) {
    struct chunk *own c = a->top;
    a->top = c->prev;
    free(c);
  }
  free(a);
}

region_mark size_t arena_mark(const struct arena *ref(_) a) {
  return a->top ? a->top->base + a->top->used : 0;
}

// The arena changes behind a shared reference (interior mutability, like
// a Cell): the chunk list is only touched here and in arena_alloc.
region_release void arena_release(const struct arena *ref(_) a, size_t mark) {
  unchecked {
    struct arena *m = (struct arena *)a;
    while (m->top && m->top->base > mark) {
      struct chunk *c = m->top;
      m->top = c->prev;
      free(c);
    }
    if (m->top)
      m->top->used = mark > m->top->base ? mark - m->top->base : 0;
  }
}

void *mut(region) arena_alloc(const struct arena *ref(region) a, size_t n) {
  unchecked {
    struct arena *m = (struct arena *)a;
    n = (n + 15) & ~(size_t)15;
    struct chunk *c = m->top;
    if (!c || c->cap - c->used < n) {
      size_t cap = n > CHUNK_MIN ? n : CHUNK_MIN;
      if (c && cap < c->cap * 2)
        cap = c->cap * 2;
      struct chunk *nc = malloc(sizeof *nc + cap);
      if (!nc) {
        fputs("bc-check: out of memory\n", stderr);
        exit(1);
      }
      nc->base = c ? c->base + c->cap : 0;
      nc->cap = cap;
      nc->used = 0;
      nc->prev = c;
      m->top = nc;
      c = nc;
    }
    void *p = c->data + c->used;
    c->used += n;
    return p;
  }
}

void *mut(region) arena_zalloc(const struct arena *ref(region) a, size_t n) {
  void *mut(region) p = arena_alloc(a, n);
  memset(p, 0, n);
  return p;
}
