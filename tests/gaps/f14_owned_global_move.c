// f14 FALSE POSITIVE: moving an owner into an owned global. The README says
// a global needs `static T *own g;` exactly when "owned memory is moved in
// and out of it", but an own parameter or local assigned to one is still
// reported as leaking: the assignment isn't taken as a move (a fresh call
// result, `g = strdup(..)`, is accepted). The setter of every
// process-wide setting looks like this.
// Rust: *GLOBAL.lock().unwrap() = Some(name) moves it.
// FIXED (restructure): a store into an owned global moves the owner.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

static char *own program_name;

// takes ownership of name
void set_program_name(char *own name) {
  free(program_name);
  program_name = name;
}

void set_default_name(void) {
  char *own n = strdup("a.out");
  free(program_name);
  program_name = n;
}

int main(void) {
  set_default_name();
  set_program_name(strdup("lendle"));
  puts(program_name ? program_name : "?");
  free(program_name);
  program_name = NULL;
  return 0;
}
