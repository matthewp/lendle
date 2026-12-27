// r00 (curl trial): curl's debug allocator. curl_dbg_malloc(size, line,
// __FILE__) has one pointer parameter, so lifetime elision makes its
// result a shared borrow of the __FILE__ literal: every write through
// malloc'd memory fails (536 errors in the lib/ baseline). Fixed by
// alloc_like / dealloc_like, which make the wrappers malloc and free.
#include <stddef.h>
#include <string.h>
#include "lendle.h"

// (not a bounds test: its indexing and pointer arithmetic go unchecked)
#pragma lendle no_bounds

void *curl_dbg_malloc(size_t size, int line, const char *source);
alloc_like void *curl_dbg_malloc2(size_t size, int line, const char *source);
dealloc_like void curl_dbg_free2(void *ptr, int line, const char *source);

char *own dup3_unannotated(const char *in) {
  char *p = curl_dbg_malloc(4, __LINE__, __FILE__);
  if (!p)
    return NULL;
  memcpy(p, in, 3); // expect-error: cannot borrow
  p[3] = 0; // expect-error: cannot assign through shared reference
  return p; // expect-error: cannot store a borrowed pointer
}

char *own dup3(const char *in) {
  char *p = curl_dbg_malloc2(4, __LINE__, __FILE__);
  if (!p)
    return NULL;
  memcpy(p, in, 3);
  p[3] = 0;
  return p;
}

void roundtrip(void) {
  char *own p = curl_dbg_malloc2(4, __LINE__, __FILE__);
  char *own q = curl_dbg_malloc2(4, __LINE__, __FILE__);
  curl_dbg_free2(p, __LINE__, __FILE__);
  curl_dbg_free2(q, __LINE__, __FILE__);
}
