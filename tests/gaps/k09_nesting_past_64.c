// k09 FIXED (fail closed): a struct whose owned fields are nested past the
// limit is an error where it is declared ([nesting-depth]).
//
// k09 KNOWN (as found) (docs/core.md: "nesting up to FIELD_DEPTH (64)"; h58 at its
// new limit): owned fields nested more than 64 structs deep by value are
// skipped by the walks over a struct's owned fields. h58 moved the limit
// from 8 to 64. Past it, an `uninit` body that sets nothing passes with no
// diagnostic. The call side doesn't apply the effect that deep either, so
// the caller's read is still "uninitialized": the pair fails closed here
// (and a correct init function would be a false positive at the caller).
// 65 levels of by-value nesting doesn't happen in hand-written code; it is
// recorded because the body-side skip is silent, where the 255 status-site
// cap (k08) says so.
// Rust: no depth limit; E0381 for the uninitialized field.
// Generated (65 levels).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lendle.h"
struct N0 { char *own s; };
struct N1 { int k; struct N0 in; };
struct N2 { int k; struct N1 in; };
struct N3 { int k; struct N2 in; };
struct N4 { int k; struct N3 in; };
struct N5 { int k; struct N4 in; };
struct N6 { int k; struct N5 in; };
struct N7 { int k; struct N6 in; };
struct N8 { int k; struct N7 in; };
struct N9 { int k; struct N8 in; };
struct N10 { int k; struct N9 in; };
struct N11 { int k; struct N10 in; };
struct N12 { int k; struct N11 in; };
struct N13 { int k; struct N12 in; };
struct N14 { int k; struct N13 in; };
struct N15 { int k; struct N14 in; };
struct N16 { int k; struct N15 in; };
struct N17 { int k; struct N16 in; };
struct N18 { int k; struct N17 in; };
struct N19 { int k; struct N18 in; };
struct N20 { int k; struct N19 in; };
struct N21 { int k; struct N20 in; };
struct N22 { int k; struct N21 in; };
struct N23 { int k; struct N22 in; };
struct N24 { int k; struct N23 in; };
struct N25 { int k; struct N24 in; };
struct N26 { int k; struct N25 in; };
struct N27 { int k; struct N26 in; };
struct N28 { int k; struct N27 in; };
struct N29 { int k; struct N28 in; };
struct N30 { int k; struct N29 in; };
struct N31 { int k; struct N30 in; };
struct N32 { int k; struct N31 in; };
struct N33 { int k; struct N32 in; };
struct N34 { int k; struct N33 in; };
struct N35 { int k; struct N34 in; };
struct N36 { int k; struct N35 in; };
struct N37 { int k; struct N36 in; };
struct N38 { int k; struct N37 in; };
struct N39 { int k; struct N38 in; };
struct N40 { int k; struct N39 in; };
struct N41 { int k; struct N40 in; };
struct N42 { int k; struct N41 in; };
struct N43 { int k; struct N42 in; };
struct N44 { int k; struct N43 in; };
struct N45 { int k; struct N44 in; };
struct N46 { int k; struct N45 in; };
struct N47 { int k; struct N46 in; };
struct N48 { int k; struct N47 in; };
struct N49 { int k; struct N48 in; };
struct N50 { int k; struct N49 in; };
struct N51 { int k; struct N50 in; };
struct N52 { int k; struct N51 in; };
struct N53 { int k; struct N52 in; };
struct N54 { int k; struct N53 in; };
struct N55 { int k; struct N54 in; };
struct N56 { int k; struct N55 in; };
struct N57 { int k; struct N56 in; };
struct N58 { int k; struct N57 in; };
struct N59 { int k; struct N58 in; };
struct N60 { int k; struct N59 in; };
struct N61 { int k; struct N60 in; };
struct N62 { int k; struct N61 in; };
struct N63 { int k; struct N62 in; };
struct N64 { int k; struct N63 in; };
struct N65 { int k; struct N64 in; }; // expect-error: 'N65' holds owned fields nested more than 64 structs deep

// sets nothing
void n_init(struct N65 *uninit x) { (void)x; } // (refused at the struct)

int main(void) {
  struct N65 v;
  n_init(&v);
  free(v.in.in.in.in.in.in.in.in.in.in.in.in.in.in.in.in.in.in.in.in.in.in.in.in.in.in.in.in.in.in.in.in.in.in.in.in.in.in.in.in.in.in.in.in.in.in.in.in.in.in.in.in.in.in.in.in.in.in.in.in.in.in.in.in.in.s); // frees an uninitialized pointer // expect-error: use of uninitialized owned pointer
  return 0;
}
