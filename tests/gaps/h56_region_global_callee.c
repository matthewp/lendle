// h56 HOLE: a store into a ref(region) global is checked against the
// function's own 'region, and a function that opened no region passes. But
// a callee's 'region is the *caller's current region*, which may be one the
// caller opened and is about to release: the global then outlives its
// memory, and neither function gets a diagnostic. (cgull's `last_error` is
// this shape.) The caller-side rule that would catch it, "a call made with
// a region open may store that region's memory in any ref(region) global",
// doesn't exist; h42 is the same gap for struct arguments.
// Rust: a static can't hold a reference with a caller-chosen lifetime at
// all (only 'static).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

region_mark size_t cg_mark(void);
region_release void cg_release(size_t mark);
char *mut(region) cg_strdup(const char *s);

static const char *ref(region) last_error;

void fail(const char *why) { last_error = cg_strdup(why); } // fine by itself

int parse(const char *text) {
  size_t m = cg_mark(); // scratch space for this parse
  int bad = text[0] == '!';
  if (bad)
    fail("unexpected '!'"); // expect-error: storing memory from a region opened in this function where the caller can see it
  cg_release(m);
  return bad ? -1 : 0;
}

int main(void) {
  size_t m = cg_mark();
  if (parse("!x") != 0)
    puts(last_error); // use after free
  cg_release(m);
  return 0;
}

// --- a tiny region allocator so the case runs (trusted: bodies not checked)
static char *blocks[64];
static size_t nblocks;
unsafe region_mark size_t cg_mark(void) { return nblocks; }
unsafe region_release void cg_release(size_t mark) {
  while (nblocks > mark)
    free(blocks[--nblocks]);
}
unsafe char *mut(region) cg_strdup(const char *s) {
  char *p = strdup(s);
  if (!p || nblocks == 64)
    abort();
  blocks[nblocks++] = p;
  return p;
}
