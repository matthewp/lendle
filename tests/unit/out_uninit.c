// T *own *uninit out: an out-only owned out-parameter. The callee sets *out
// on every path without reading or freeing it first; the caller's pointer
// may hold nothing before the call (but must not still own something) and
// owns the result afterwards. Without uninit, T *own * is in/out (getline).
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

int get(char *own *uninit out) {
  *out = malloc(4);
  return *out != NULL;
}

int get_or_null(char *own *uninit out, int k) {
  if (k) {
    *out = NULL;
    return -1;
  }
  *out = strdup("x");
  return 0;
}

int get_forgets(char *own *uninit out, int k) {
  if (k)
    return -1; // expect-error: '*out' is not initialized before returning, but 'out' is an uninit parameter
  *out = strdup("x");
  return 0;
}

int get_reads(char *own *uninit out) {
  free(*out); // expect-error: use of uninitialized owned pointer '*out'
  *out = NULL;
  return 0;
}

int get_inout(char *own *out) {
  free(*out);
  *out = strdup("x");
  return 0;
}

void callers(void) {
  char *own d;
  get(&d);
  free(d);
  get(&d); // reused after the free
  free(d);
  char *own e;
  get_or_null(&e, 1);
  free(e);
  char *own f = malloc(1);
  get(&f); // expect-error: passing 'f' as uninit leaks 'f'
  free(f);
  char *own g;
  get_inout(&g); // expect-error: use of uninitialized owned pointer 'g'
  free(g);
}

void forgets_to_free(void) {
  char *own d;
  get(&d);
} // expect-error: 'd' leaks

// an optional out-parameter: nothing to set when it is null
int get_opt(char *own *uninit out) {
  if (out)
    *out = strdup("x");
  return 0;
}

// passed on to another out-parameter
int get_fwd(char *own *uninit out) {
  int r = get(out);
  return r;
}

int get_fwd_free(char *own *uninit out) {
  get(out);
  free(*out);
  return 0; // expect-error: '*out' is moved out of a borrowed struct and not replaced before returning
}
