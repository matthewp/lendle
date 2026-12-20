// c09 (cgull trial, false positive 3, fixed): a status code says whether
// an out-parameter was filled. `if (call(&a, &data) != CALL_DONE) return
// -1;` leaked 'data' on the early return as far as lendle could tell: it
// didn't tie data's null-ness to the status. In cgull: 7 sites, worked
// around with free(data) on the failure path. Now `call` says so:
// ok_if(CALL_DONE) is what success is, and on_ok makes the write to *data
// happen only then. On failure the caller's variable is as it was before
// the call, or NULL (the callee may null it).
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

enum { CALL_DONE, CALL_MISSING, CALL_FAILED };
ok_if(CALL_DONE) int call(int what, char *own *uninit on_ok data);

int use(int what) {
  char *own data;
  if (call(what, &data) != CALL_DONE)
    return -1;
  int n = (int)strlen(data);
  free(data);
  return n;
}

// through a status variable, as cgull's callers do
int use_state(int what) {
  char *own data;
  int state = call(what, &data);
  if (state != CALL_DONE)
    return -1;
  free(data);
  return 0;
}

// the old workaround: data may be uninitialized on failure now, so it
// needs to start out NULL
int use2(int what) {
  char *own data;
  if (call(what, &data) != CALL_DONE) {
    free(data); // expect-error: use of uninitialized owned pointer 'data'
    return -1;
  }
  int n = (int)strlen(data);
  free(data);
  return n;
}

// the null idiom, with the status ignored, works if data starts out NULL
int use3(int what) {
  char *own data = NULL;
  call(what, &data);
  if (!data)
    return -1;
  int n = (int)strlen(data);
  free(data);
  return n;
}

// handing data on whatever the outcome (cgull's call_rows)
void rows_of(int state, char *own data);
void use4(int what) {
  char *own data = NULL;
  int state = call(what, &data);
  rows_of(state, data);
}
