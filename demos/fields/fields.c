// fields: print one column of CSV from stdin, dropping consecutive repeats
// (like `cut -d, -fN | uniq`).
//
//   fields 2 < people.csv
//
// Lifetimes: a `struct LT(splitter, a)` iterator borrows the line it
// splits. split_next takes the iterator mutably for lifetime b, but returns
// a field with lifetime a: the field borrows the line, not the iterator, so
// the loop can call split_next again while earlier fields are alive. The
// previous field is kept as an owned copy, because the line buffer is
// overwritten by the next fgets.
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

// (it walks its text with plain pointers and indexes, which bounds checking
// refuses outside a slice type: this demo is about ownership, so it opts out)
#pragma lendle no_bounds

struct lifetimes(a) splitter {
  const char *ref(a) rest;
  char sep;
  bool done;
};

static struct LT(splitter, _) split_init(const char *s, char sep) {
  struct LT(splitter, _) it = {s, sep, false};
  return it;
}

// The next field (not NUL-terminated) and its length, or NULL at the end.
lifetimes(a, b) static const char *ref(a)
split_next(struct LT(splitter, a) *mut(b) it, size_t *len) {
  if (it->done)
    return NULL;
  const char *start = it->rest;
  const char *end = strchr(start, it->sep);
  if (end) {
    *len = (size_t)(end - start);
    it->rest = end + 1;
  } else {
    *len = strlen(start);
    it->done = true;
  }
#ifdef BUG_RETURN_ITER
  return (const char *)it; // expect-error(BUG_RETURN_ITER): returned borrow has lifetime 'b' but the signature promises 'a'
#else
  return start;
#endif
}

int main(int argc, char **argv) {
  int want = argc > 1 ? atoi(argv[1]) : 1;
  char line[256];
#ifdef BUG_KEEP_BORROW
  const char *prev = NULL;
  size_t prev_len = 0;
#else
  char *prev = NULL; // own: it is assigned strndup's result below
#endif
  while (fgets(line, sizeof line, stdin)) { // expect-error(BUG_KEEP_BORROW): cannot borrow 'line' as mutable because it is also borrowed as shared
    line[strcspn(line, "\r\n")] = '\0'; // expect-error(BUG_KEEP_BORROW): cannot assign to 'line[]' because it is borrowed
    struct LT(splitter, _) it = split_init(line, ',');
    const char *field = NULL;
    size_t len = 0;
    for (int i = 0; i < want; i++) {
      field = split_next(&it, &len);
      if (!field)
        break;
    }
    if (!field)
      continue;
#ifdef BUG_CLOBBER_LINE
    line[0] = '#'; // expect-error(BUG_CLOBBER_LINE): cannot assign to 'line[]' because it is borrowed
#endif
#ifdef BUG_KEEP_BORROW
    if (prev && prev_len == len && memcmp(prev, field, len) == 0)
      continue;
    printf("%.*s\n", (int)len, field);
    prev = field;
    prev_len = len;
#else
    if (prev && strlen(prev) == len && memcmp(prev, field, len) == 0)
      continue;
    printf("%.*s\n", (int)len, field);
    free(prev);
    prev = strndup(field, len);
#endif
  }
#ifndef BUG_KEEP_BORROW
#ifndef BUG_LEAK_PREV
  free(prev);
#endif
#endif
  return 0; // expect-error(BUG_LEAK_PREV): 'prev' leaks
}
