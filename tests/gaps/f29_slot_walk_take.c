// f29 FIXED: a take through a pointer that is an exact alias of the slot
// records which pointer it went through; storing through that pointer
// again puts the slot back, as long as the pointer wasn't re-pointed in
// between.
//
// f29 FALSE POSITIVE (a variant of f23 that its fix doesn't reach; found
// in the hash chain of an LRU cache): removing from a chain through a
// pointer to the link that owns the entry. After the walk, the entry is
// taken out of the slot and tested for NULL; the NULL path returns
// without "putting it back" and is refused:
// "'c->bucket[]' is moved out of a borrowed struct and not replaced".
//
//   struct ent *own *slot = &c->bucket[h];
//   while (*slot && strcmp((*slot)->key, key) != 0)
//     slot = &(*slot)->hnext;
//   struct ent *own e = *slot;
//   if (!e) return;          // nothing was taken
//   *slot = e->hnext;
// f23 made "a NULL test of the taken owner discharges the duty on the
// null branch" work when the slot is one known place (no loop: accepted
// below). Once the slot has been walked it may be one of several places,
// and the discharge is skipped. Testing `*slot` before taking it is
// accepted, so there is a way round; the take-then-test order is the
// common one.
//
// Rust: `match slot.take() { None => return, Some(e) => { *slot = e.hnext; } }`
// compiles (twin).
// Matrix: `duty_holder` has "a pop whose take is tested NULL" for a field
// of a parameter. Missing: the same through a slot pointer that a loop
// has stepped (an inexact alias), over a field and over an array element.
// Cause (likely): core/analyze.c: the take remembers "the place it was
// taken from" on the owned local only when that place is exact; through
// an inexact alias the move is recorded on the path as written
// (moved_through), and refine-on-NULL has nothing to undo.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

// (not a bounds test: its indexing and pointer arithmetic go unchecked)
#pragma lendle no_bounds

#define NBUCKET 8
struct ent {
  struct ent *own hnext;
  char *own key;
  int value;
};
struct table {
  struct ent *own bucket[NBUCKET];
  struct ent *own overflow;
};

static unsigned hash(const char *s) {
  unsigned h = 5381;
  while (*s)
    h = h * 33 + (unsigned char)*s++;
  return h % NBUCKET;
}

static int table_put(struct table *t, const char *key, int value) {
  struct ent *own e = malloc(sizeof *e);
  if (!e)
    return -1;
  e->key = strdup(key);
  e->value = value;
  unsigned h = hash(key);
  e->hnext = t->bucket[h];
  t->bucket[h] = e;
  return 0;
}

// correct: walk to the owning link, take, test, unlink
static void table_del(struct table *t, const char *key) {
  struct ent *own *slot = &t->bucket[hash(key)];
  while (*slot && strcmp((*slot)->key, key) != 0)
    slot = &(*slot)->hnext;
  struct ent *own e = *slot;
  if (!e)
    return;
  *slot = e->hnext;
  free(e->key);
  free(e);
}

// the same over a single field
static void overflow_del(struct table *t, const char *key) {
  struct ent *own *slot = &t->overflow;
  while (*slot && strcmp((*slot)->key, key) != 0)
    slot = &(*slot)->hnext;
  struct ent *own e = *slot;
  if (!e)
    return;
  *slot = e->hnext;
  free(e->key);
  free(e);
}

// accepted: no walk (f23)
static void table_pop(struct table *t, unsigned h) {
  struct ent *own *slot = &t->bucket[h % NBUCKET];
  struct ent *own e = *slot;
  if (!e)
    return;
  *slot = e->hnext;
  free(e->key);
  free(e);
}

// accepted: test the slot, then take
static void table_del_test_first(struct table *t, const char *key) {
  struct ent *own *slot = &t->bucket[hash(key)];
  while (*slot && strcmp((*slot)->key, key) != 0)
    slot = &(*slot)->hnext;
  if (!*slot)
    return;
  struct ent *own e = *slot;
  *slot = e->hnext;
  free(e->key);
  free(e);
}

static void chain_free(struct ent *own e) {
  while (e) {
    struct ent *own next = e->hnext;
    free(e->key);
    free(e);
    e = next;
  }
}

// still refused: walked, taken, and not put back (the rest of the chain
// is freed instead of relinked)
void table_del_unlinked(struct table *t, const char *key) {
  struct ent *own *slot = &t->bucket[hash(key)];
  while (*slot && strcmp((*slot)->key, key) != 0)
    slot = &(*slot)->hnext;
  struct ent *own e = *slot;
  if (!e)
    return;
  chain_free(e);
} // expect-error: '*slot' is moved out of a borrowed struct and not replaced // expect-error: 't->bucket[]' is moved out of a borrowed struct and not replaced

int main(void) {
  struct table *own t = calloc(1, sizeof *t);
  if (!t)
    return 1;
  table_put(t, "a", 1);
  table_put(t, "b", 2);
  table_put(t, "c", 3);
  table_del(t, "a");
  table_del(t, "zz");
  overflow_del(t, "a");
  table_del_test_first(t, "b");
  for (unsigned h = 0; h < NBUCKET; h++)
    while (t->bucket[h])
      table_pop(t, h);
  chain_free(t->overflow);
  free(t);
  puts("ok");
  return 0;
}
