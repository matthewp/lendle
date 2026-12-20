// r18 (curl trial): an out-param left untouched on a documented error
// path (curl_url_get() returns CURLUE_BAD_HANDLE without writing *part).
// on_ok says the write happens only on success.
#include <stddef.h>
#include "lendle.h"

int get_plain(void *h, char *own *uninit part) {
  if (!h)
    return 1; // expect-error: '*part' is not initialized before returning
  *part = NULL;
  return 0;
}
ok_if(0) int get(void *h, char *own *uninit on_ok part) {
  if (!h)
    return 1;
  *part = NULL;
  return 0;
}
