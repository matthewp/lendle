// m05 KNOWN (docs/core.md, "Calls lendle can't see"): a prototype written
// in checked code is a promise its definition is held to where that is
// checked. Lendle checks one file at a time, so a prototype of a
// library's function copied into a project file (rather than included
// from the library's header) is read as a checked declaration: its
// pointers are borrows for the call, and nothing checks that.
#include "lendle.h"

int ext_register(char *name); // defined in a library, which keeps name

void reg(void) {
  char name[16] = "x";
  ext_register(name); // known-gap: may keep this pointer
}
