// c09 (cgull trial, false positive 3, still open): a status code says
// whether an out-parameter was filled. `if (call(&a, &data) != CALL_DONE)
// return -1;` leaks 'data' on the early return as far as lendle can tell:
// it doesn't tie data's null-ness to the status. In cgull: 7 sites, worked
// around with free(data) on the failure path (a no-op there, as dropping
// None is in Rust) or by moving data elsewhere first. A fix needs the
// status tied to the out-parameter in both caller and callee (an
// annotation saying which result means "filled", and path facts that
// follow the status through variables); see the README.
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

enum { CALL_DONE, CALL_FAILED };
int call(int what, char *own *uninit data);

int use(int what) {
  char *own data;
  if (call(what, &data) != CALL_DONE)
    return -1; // known-fp: 'data' leaks
  int n = (int)strlen(data);
  free(data);
  return n;
}

// the workaround
int use2(int what) {
  char *own data;
  if (call(what, &data) != CALL_DONE) {
    free(data);
    return -1;
  }
  int n = (int)strlen(data);
  free(data);
  return n;
}

// the null idiom is understood
int use3(int what) {
  char *own data;
  call(what, &data);
  if (!data)
    return -1;
  int n = (int)strlen(data);
  free(data);
  return n;
}
