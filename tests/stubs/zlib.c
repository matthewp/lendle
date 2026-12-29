// stubs/zlib.h on code that uses zlib.
// needs-header: zlib.h
// clang-args: -DZLIB_CONST -include stubs/zlib.h
#include <stdio.h>
#include <string.h>
#include <zlib.h>

int pack(const char *text, unsigned char *out, unsigned long cap) {
  uLongf n = cap;
  if (compress(out, &n, (const Bytef *)text, strlen(text)) != Z_OK)
    return -1;
  return (int)n;
}

int stream(const unsigned char *in, unsigned len) {
  unsigned char out[256];
  z_stream z;
  memset(&z, 0, sizeof z);
  if (deflateInit(&z, Z_DEFAULT_COMPRESSION) != Z_OK)
    return -1;
  z.next_in = in;
  z.avail_in = len;
  z.next_out = out;
  z.avail_out = sizeof out;
  int rc = deflate(&z, Z_FINISH);
  deflateEnd(&z);
  return rc;
}

int lines(const char *path) {
  gzFile f = gzopen(path, "rb");
  if (!f)
    return -1;
  char buf[128];
  int n = 0;
  while (gzgets(f, buf, sizeof buf))
    n++;
  if (n == 0)
    return 0; // expect-error: 'f' leaks
  gzclose(f);
  return n;
}
