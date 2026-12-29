// m04 KNOWN by design (docs/core.md, "Calls lendle can't see"): a pointer
// to const data that holds no pointers (a const char *) is taken to be
// only read for the call, though a library may keep it (h_set_label keeps
// the label, as openlog does its ident; the C library table knows
// openlog). Most libraries copy such strings; one that doesn't is
// redeclared with ref(static).
#include "lendle.h"
#include "m_lib.h"

void label(HANDLE *h) {
  char name[16] = "worker";
  h_set_label(h, name); // known-gap: may keep this pointer
}
