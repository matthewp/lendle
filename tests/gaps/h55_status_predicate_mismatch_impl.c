// The definition for h55_status_predicate_mismatch.c (see there): its
// ok_unless(0) disagrees with the header's ok_if(0), and nothing says so.
#include <stdlib.h>
#include <string.h>
#include "h55_status_predicate_mismatch.h"

// written by someone who reads "non-zero means found"
ok_unless(0) int cfg_get(const char *key, char *own *uninit on_ok out) { // expect-error: this declaration of 'cfg_get' doesn't have the annotations of its definition
  if (strcmp(key, "home") != 0)
    return 0; // not found: *out left alone // expect-error: '*out' is not initialized before returning
  *out = strdup("/home/me");
  if (!*out)
    return 0;
  return 1; // expect-error: '*out' holds an owned pointer on a return that fails
}
