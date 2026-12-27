// f17 FIXED: an assignment used as a null test (`if (!(p = malloc(n)))`,
// through casts and commas) refines the place assigned.
//
// (as found:)
// f17 FALSE POSITIVE: an assignment used as a truth value. The README
// lists `if ((p = malloc(n)) == NULL)` among the null tests it
// understands, and it does; the same test without the comparison isn't
// one. `if (!(p = malloc(n))) return;` is at least as common, and so is
// `if ((p = f())) { ... }` and `while ((p = next())) { ... }`. On the
// branch where the pointer is NULL it "leaks", or "may leak" at the end.
// Also not understood: `(void *)p == NULL`, `p == (char *)0`.
// Rust: `let Some(p) = alloc() else { return };`, `if let Some(p) = f()`,
// `while let Some(p) = next()`: accepted.
// Matrix: the status rows enumerate the ways C tests a status (==, !=,
// < 0, a local, a flag); there is no row for the ways C tests a pointer
// for NULL. Missing row: null test x form (p, !p, == NULL, != NULL,
// NULL ==, an assignment with and without a comparison, through a cast,
// in if / while / for / ?: / && / ||).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

// (not a bounds test: its indexing and pointer arithmetic go unchecked)
#pragma lendle no_bounds

// the next word of *s as a new string, or NULL at the end
static char *own next_word(const char *ref(static) *s) {
  while (**s == ' ')
    ++*s;
  size_t n = strcspn(*s, " ");
  if (!n)
    return NULL;
  char *own w = strndup(*s, n);
  *s += n;
  return w;
}

// understood
static int with_comparison(const char *s) {
  char *own p;
  if ((p = strdup(s)) == NULL)
    return -1;
  puts(p);
  free(p);
  return 0;
}

// the same test, written the other common way
static int negated(const char *s) {
  char *own p;
  if (!(p = strdup(s)))
    return -1;
  puts(p);
  free(p);
  return 0;
}

static void truthy(const char *s) {
  char *own p;
  if ((p = strdup(s))) {
    puts(p);
    free(p);
  }
}

static int count_words(const char *ref(static) s) {
  int words = 0;
  char *own w;
  while ((w = next_word(&s))) {
    words++;
    free(w);
  }
  return words;
}

static int through_cast(const char *s) {
  char *own p = strdup(s);
  if ((void *)p == NULL)
    return -1;
  free(p);
  return 0;
}

int main(void) {
  with_comparison("a");
  negated("b");
  truthy("c");
  printf("%d\n", count_words("one two three"));
  return through_cast("d");
}
