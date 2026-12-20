// c06 (cgull trial, false positive 2): an out-only owned out-parameter.
// `char *own d; get(&d);` gave "use of uninitialized owned pointer 'd'":
// T *own * is always in/out (getline's lineptr), and `char *own *uninit
// out` was accepted but changed nothing. In cgull: 9 sites, worked around
// with `= NULL`. Now `uninit` on a T *own * parameter makes it out-only:
// the callee must set *out on every path, and the caller's pointer needn't
// hold anything first. The plain version stays in/out by design.
#include <stdlib.h>
#include "lendle.h"

int get(char *own *uninit out) { *out = malloc(4); return *out != NULL; }
int get2(char *own *out) { *out = malloc(4); return *out != NULL; }
void u1(void) { char *own d; get(&d); free(d); }
void u2(void) { char *own d; get2(&d); free(d); } // expect-error: use of uninitialized owned pointer 'd'
