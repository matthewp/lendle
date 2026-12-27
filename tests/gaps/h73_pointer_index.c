// h73 PARTLY FIXED: a pointer used as an array (indexed with anything but
// 0, stepped, offset) points to one summary place for all its elements
// (docs/core.md, "Elements of many"). (b) and (c) are errors now: two
// holders in one heap block share the summary (ws[].h), so the take
// through ws[0].h is pending when ws is freed; an uninit parameter that is
// indexed is [repointed-param]. (a) and (d) stay known gaps by design: the
// summary is index-insensitive, so a store to any element refills it (as
// Rust's borrow checker treats a slice's elements, only Rust also refuses
// the move out of `arr[0]` in the first place).
//
// h73 HOLE (silent; a missing dimension: a pointer used as an array):
// `p[i]` through a pointer is the same place as `*p` for every i, and
// that one place gets strong updates.
//
// For an array type (`struct h a[4]`, `char *own t[2]`) lendle knows the
// element stands for many: owners in it are untracked (`loose`, f19/k05)
// and pointers kept in it are a grow-only summary. For a *pointer*
// indexed the same way (`struct h *arr`, a heap array, a parameter with
// a count) the front end lowers `arr[i]` to a plain dereference, so
// `arr[0].s` and `arr[1].s` are one fully tracked place:
//   (a) free(arr[0].s); arr[1].s = NULL;       "put back": accepted. The
//       caller's arr[0].s dangles and arr[1].s leaks.
//   (b) ws[0].h = &v; ws[1].h = &u;            a strong update on one
//       alias key: a drop through ws[0].h is booked on u, v is freed twice.
//   (c) an `uninit` parameter filled at index 1 counts as filled.
//   (d) the pre-C99 "struct hack" (`char *own items[1]` used as a longer
//       array): since round 4 a one-element array's element is tracked
//       like a field (h65), so items[0] and items[i] are one place too.
// The correct versions of the same code are rejected: see f22.
//
// Rust: slices and Vec. (a) `drop(arr[0].s)` is E0508 (cannot move out
// of a slice); (b) is E0507 for the drop through the reference, and two
// elements are distinct places for `ws[0].h = ..; ws[1].h = ..`.
// Matrix: `*_element` cells cover `T a[N]`. Missing: the pointer-as-array
// spelling of each (`T *p` + `p[i]`, `p + i`, `*(p + i)`), for a heap
// block, a parameter and an owned field, and the `[1]` trailing array.
// Listed: README "Index-insensitive" says a[i] and a[j] are one place,
// but promises elements of arrays of owners have *no* state. Here they
// have one shared, strongly updated state.
// Cause: tool/Frontend.cpp lowers ArraySubscriptExpr on a pointer base
// (and `*(p + i)`) to PK_DEREF with no PK_INDEX, so place.loose
// (core/analyze.c:402) and summary_place() (2944) never see an index;
// precise_key() then treats `ws->h` as one storage location because `ws`
// is owned (or an un-repointed parameter). For (d), the count==1 test in
// summary_place / struct place assumes a one-element array has one
// element.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

// (not a bounds test: its indexing and pointer arithmetic go unchecked)
#pragma lendle no_bounds

struct h {
  char *own s;
};
struct lifetimes(a) hold {
  struct h *mut(a) h;
};
struct argv1 {
  size_t n;
  char *own items[1]; // really n of them
};

static void h_drop(struct h *drop p) { free(p->s); }

// (a) frees element 0, "repairs" element 1
static void reset_first(struct h *arr) {
  free(arr[0].s);
  arr[1].s = NULL; // arr[1].s leaks, arr[0].s dangles
} // known-gap: is moved out of a borrowed struct and not replaced (index-insensitive: a store to any element refills the summary)

// (b) two holders in one heap block
static void two_holders(void) {
  struct h v, u;
  v.s = strdup("v");
  u.s = strdup("u");
  struct hold *own ws = calloc(2, sizeof *ws);
  if (!ws)
    exit(1);
  ws[0].h = &v;
  ws[1].h = &u;
  h_drop(ws[0].h); // drops v; lendle books it on u
  free(ws); // expect-error: 'ws[].h->s' is moved out of a borrowed struct and not replaced before 'ws' changes
  free(v.s); // double free // expect-error: use of moved value 'v.s'
} // (and u.s leaks)

// (c) fills the wrong element
static void init_second(struct h *uninit p) {
  p[1].s = NULL; // expect-error: points elsewhere or past its first element: use another variable for the new target [repointed-param]
}

// (d) the struct hack
static void argv_reset_first(struct argv1 *v) {
  free(v->items[0]);
  v->items[1] = NULL; // the wrong one (the caller guarantees n >= 2)
} // known-gap: is moved out of a borrowed struct and not replaced (as (a))

int main(int argc, char **argv) {
  (void)argv;
  switch (argc) {
  case 1: {
    struct h *own arr = calloc(2, sizeof *arr);
    if (!arr)
      return 1;
    unsafe { // (setting up two elements is itself rejected: f22)
      arr[0].s = strdup("zero");
      arr[1].s = strdup("one");
    }
    reset_first(arr);
    unsafe {
      puts(arr[0].s); // use after free
      free(arr[0].s); // double free
      free(arr);
    }
    break;
  }
  case 2: two_holders(); break;
  case 3: {
    struct h *own arr = malloc(2 * sizeof *arr);
    if (!arr)
      return 1;
    init_second(arr);
    free(arr->s); // arr[0].s was never set
    free(arr);
    break;
  }
  default: {
    struct argv1 *own v = malloc(sizeof *v + sizeof v->items[0]);
    if (!v)
      return 1;
    v->n = 2;
    unsafe {
      v->items[0] = strdup("zero");
      v->items[1] = strdup("one");
    }
    argv_reset_first(v);
    unsafe {
      puts(v->items[0]); // use after free
      free(v);
    }
    break;
  }
  }
  return 0;
}
