// tokenize: split each line of stdin into tokens (numbers, names,
// operators), allocating them from an arena that is rewound per line.
//
//   echo "x = 3 * (y + 42)" | tokenize
//
// Regions: arena_mark (a region_mark function) opens a region; everything
// allocated with a `region` lifetime belongs to the innermost open region;
// arena_release (a region_release function) closes the region and every
// region opened after it, which invalidates all their allocations. The
// checker tracks the stack of open regions through the control flow.
//
// The arena itself mutates through a shared reference (interior
// mutability), so its few lines of pointer arithmetic sit in `unsafe`
// blocks: the escape hatch, like Rust's.
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

// (it walks its text with plain pointers and indexes, which bounds checking
// refuses outside a slice type: this demo is about ownership, so it opts out)
#pragma lendle no_bounds

struct arena {
  char *own mem;
  size_t cap, used;
};

static struct arena *own arena_new(size_t cap) {
  struct arena *a = malloc(sizeof *a);
  if (!a)
    exit(1);
  a->mem = malloc(cap);
  if (!a->mem)
    exit(1);
  a->cap = cap;
  a->used = 0;
  return a;
}

static void arena_free(struct arena *own a) {
  free(a->mem);
  free(a);
}

region_mark static size_t arena_mark(const struct arena *a) {
  return a->used;
}

region_release static void arena_release(const struct arena *a, size_t mark) {
  unsafe {
    ((struct arena *)a)->used = mark;
  }
}

static void *mut(region) arena_alloc(const struct arena *ref(region) a, size_t n) {
  unsafe {
    struct arena *m = (struct arena *)a;
    n = (n + 7) & ~(size_t)7;
    if (m->used + n > m->cap) {
      fprintf(stderr, "arena full\n");
      exit(1);
    }
    void *p = m->mem + m->used;
    m->used += n;
    return p;
  }
}

static char *mut(region) arena_strndup(const struct arena *ref(region) a,
                                      const char *s, size_t n) {
  char *p = arena_alloc(a, n + 1);
  memcpy(p, s, n);
  p[n] = '\0';
  return p;
}

enum kind { NUMBER, NAME, OP };

struct lifetimes(r) token {
  enum kind kind;
  const char *ref(r) text;
};

struct lifetimes(r) tokens {
  struct LT(token, r) *mut(r) items;
  size_t count;
};

static struct LT(tokens, region) tokenize(const struct arena *ref(region) a,
                                          const char *line) {
  size_t n = strlen(line);
  struct LT(tokens, region) ts = {NULL, 0};
  ts.items = arena_alloc(a, (n + 1) * sizeof *ts.items);
  size_t i = 0;
  while (i < n) {
    unsigned char c = (unsigned char)line[i];
    if (isspace(c)) {
      i++;
      continue;
    }
    size_t start = i;
    enum kind k;
    if (isdigit(c)) {
      k = NUMBER;
      while (isdigit((unsigned char)line[i]))
        i++;
    } else if (isalpha(c) || c == '_') {
      k = NAME;
      while (isalnum((unsigned char)line[i]) || line[i] == '_')
        i++;
    } else {
      k = OP;
      i++;
    }
    ts.items[ts.count].kind = k;
    ts.items[ts.count].text = arena_strndup(a, line + start, i - start);
    ts.count++;
  }
  return ts;
}

static const char *ref(static) kind_name(enum kind k) {
  return k == NUMBER ? "num" : k == NAME ? "name" : "op";
}

int main(void) {
  struct arena *a = arena_new(1 << 16);
  char line[256];
  size_t lines = 0, total = 0, peak = 0;
#ifdef BUG_KEEP_TOKEN
  const char *first = NULL;
#endif
  while (fgets(line, sizeof line, stdin)) {
    size_t m = arena_mark(a); // expect-error(BUG_EARLY_EXIT): region opened here is still open when the function returns // expect-error(BUG_RETURN_IN_REGION): region opened here is still open // expect-error(BUG_FREE_ARENA_EARLY): region opened here is still open
#ifdef BUG_SKIP_COMMENT
    if (line[0] == '#')
      continue; // expect-error(BUG_SKIP_COMMENT): open regions differ between the paths that meet here
#endif
    struct LT(tokens, _) ts = tokenize(a, line);
    printf("%zu:", ++lines);
    for (size_t i = 0; i < ts.count; i++)
      printf(" %s(%s)", kind_name(ts.items[i].kind), ts.items[i].text);
    printf("\n");
#ifdef BUG_KEEP_TOKEN
    if (!first && ts.count)
      first = ts.items[0].text;
#endif
    total += ts.count;
    if (a->used > peak)
      peak = a->used;
#ifdef BUG_EARLY_EXIT
    if (ts.count == 0)
      break;
#endif
#ifdef BUG_RETURN_IN_REGION
    if (ts.count > 8) {
      arena_free(a);
      return 1;
    }
#endif
#ifdef BUG_FREE_ARENA_EARLY
    if (ts.count > 8) {
      arena_free(a); // expect-error(BUG_FREE_ARENA_EARLY): cannot move out of 'a' because it is borrowed
      printf("line too long: %s ...\n", ts.items[0].text);
      return 1;
    }
#endif
    arena_release(a, m); // expect-error(BUG_KEEP_TOKEN): region released while 'first' still points into it
  }
#ifdef BUG_KEEP_TOKEN
  if (first)
    printf("first token: %s\n", first);
#endif
  printf("%zu tokens, peak arena use %zu bytes\n", total, peak); // expect-error(BUG_EARLY_EXIT): open regions differ
  arena_free(a);
  return 0;
}
