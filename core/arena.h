// A bump allocator with regions: everything the checker core allocates
// while analysing one function lives in one region, released in one go.
#pragma once

#include <stddef.h>

#include "lendle.h"
#ifdef __LENDLE__
#pragma lendle checked
#endif

struct chunk {
  struct chunk *own prev;
  size_t base; // arena position of data[0]
  size_t cap, used;
  _Alignas(16) char data[];
};

struct arena {
  struct chunk *own top;
};

struct arena *own arena_new(void);
void arena_free(struct arena *own a);

// The current position; arena_release(a, mark) frees everything allocated
// since. Allocations made while a region is open belong to it.
region_mark size_t arena_mark(const struct arena *ref(_) a);
region_release void arena_release(const struct arena *ref(_) a, size_t mark);

// n bytes, 16-aligned, uninitialized. Exits if memory runs out.
void *mut(region) arena_alloc(const struct arena *ref(region) a, size_t n);
// The same, zeroed.
void *mut(region) arena_zalloc(const struct arena *ref(region) a, size_t n);
