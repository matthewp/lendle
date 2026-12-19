// strbuild: a growable string builder, used to join the command line into
// a sentence.
//
//   strbuild apples pears plums   ->   Hello apples, pears and plums!
//
// Ownership: the builder owns its heap buffer. sb_view lends it out
// (shared); sb_append needs the builder mutably and may realloc, so no view
// may be alive across an append: the classic iterator-invalidation bug.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lendle.h"
#pragma lendle checked

struct strbuf {
  char *own data;
  size_t len, cap;
};

static struct strbuf *own sb_new(void) {
  struct strbuf *own sb = malloc(sizeof *sb);
  if (!sb) {
    perror("malloc");
    exit(1);
  }
  sb->cap = 16;
  sb->len = 0;
  sb->data = malloc(sb->cap);
  if (!sb->data) {
    perror("malloc");
    exit(1);
  }
  sb->data[0] = '\0';
  return sb;
}

static void sb_reserve(struct strbuf *mut(_) sb, size_t extra) {
  if (sb->len + extra < sb->cap)
    return;
  size_t cap = sb->cap;
  while (cap <= sb->len + extra)
    cap *= 2;
  char *own data = realloc(sb->data, cap);
  if (!data) {
    perror("realloc");
    exit(1);
  }
#ifndef BUG_RESERVE_FORGETS
  sb->data = data;
  sb->cap = cap;
#else
  free(data);
  sb->cap = cap;
#endif
} // expect-error(BUG_RESERVE_FORGETS): 'sb->data' is moved out of a borrowed struct and not replaced before returning

static void sb_append(struct strbuf *mut(_) sb, const char *ref(_) s) {
  size_t n = strlen(s);
  sb_reserve(sb, n);
  memcpy(sb->data + sb->len, s, n + 1);
  sb->len += n;
}

// A view of the contents so far, valid until the builder is changed.
lifetimes(a) static const char *ref(a) sb_view(const struct strbuf *ref(a) sb) {
  return sb->data;
}

// Take the string out of the builder, freeing the builder.
static char *own sb_finish(struct strbuf *own sb) {
  char *own s = sb->data;
  free(sb);
  return s;
}

static void sb_free(struct strbuf *own sb) {
#ifndef BUG_FREE_LEAKS_DATA
  free(sb->data);
#endif
  free(sb); // expect-error(BUG_FREE_LEAKS_DATA): freeing 'sb' leaks 'sb->data', which it owns
}

int main(int argc, char **argv) {
  struct strbuf *own sb = sb_new();
  sb_append(sb, "Hello");
  for (int i = 1; i < argc; i++) {
    sb_append(sb, i == 1 ? " " : i == argc - 1 ? " and " : ", ");
    const char *ref(_) before = sb_view(sb);
    size_t had = strlen(before);
#ifdef BUG_VIEW_ACROSS_APPEND
    sb_append(sb, argv[i]); // expect-error(BUG_VIEW_ACROSS_APPEND): cannot borrow '*sb' as mutable because it is also borrowed as shared
    printf("%2d: %s|%s\n", i, before, sb_view(sb) + had);
#else
    printf("%2d: %s|", i, before);
    sb_append(sb, argv[i]);
    printf("%s\n", sb_view(sb) + had);
#endif
  }
#ifdef BUG_APPEND_SELF
  sb_append(sb, sb_view(sb)); // expect-error(BUG_APPEND_SELF): cannot borrow '*sb' as mutable because another argument of the same call borrows it
#endif
  sb_append(sb, "!");

  struct strbuf *own scratch = sb_new();
  sb_append(scratch, "never used");
#ifndef BUG_LEAK_SCRATCH
  sb_free(scratch);
#endif

  char *own s = sb_finish(sb);
#ifdef BUG_USE_AFTER_FINISH
  sb_append(sb, "?"); // expect-error(BUG_USE_AFTER_FINISH): use of moved value 'sb'
#endif
  puts(s);
  free(s);
  return 0; // expect-error(BUG_LEAK_SCRATCH): 'scratch' leaks
}
