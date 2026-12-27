// f12 FALSE POSITIVE: a status turned into a flag before it is tested.
// The status is followed in the local the call was assigned to, and
// through a copy of it (`err = rc;`), but `bool failed = f(..) != 0;` (or
// `ok = f(..) == 0`) loses it: both outcomes then apply on both branches.
// The same comparison written inside the `if` is understood.
// Rust: is_err() on a Result borrows it; the value stays inside.
// FIXED (restructure): a local that always holds the same test of a status
// is read as that test (find_status_vars, var_edge_outcome).
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

// (not a bounds test: its indexing and pointer arithmetic go unchecked)
#pragma lendle no_bounds

ok_if(0) int dup_upper(const char *s, char *own *uninit on_ok out) {
  char *own p = strdup(s);
  if (!p)
    return -1;
  for (char *c = p; *c; c++)
    if (*c >= 'a' && *c <= 'z')
      *c -= 32;
  *out = p;
  return 0;
}

static int last_error;

int show_flag(const char *s) {
  char *own u;
  bool failed = dup_upper(s, &u) != 0;
  if (failed)
    return -1;
  puts(u);    
  free(u);    
  return 0;
}

int show_copy(const char *s) {
  char *own u;
  int rc = dup_upper(s, &u);
  int err = rc; // kept for the log line below
  if (err) {
    last_error = err;
    return -1;
  }
  puts(u); // a copy of the status is followed
  free(u);
  return 0;
}

int main(void) { return show_flag("abc") | show_copy("def") | last_error; }
