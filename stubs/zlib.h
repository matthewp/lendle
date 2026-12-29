/* Lendle contracts for part of zlib (<zlib.h>). Without them, lendle
   knows nothing about zlib's functions: they may keep any pointer they
   are given (a z_stream, an output buffer, a length), and gzopen's
   result is a plain pointer.

     lendle app.c -- -include stubs/zlib.h

   zlib keeps nothing a caller gives it past the call, except that a
   z_stream must stay where it is between deflateInit and deflateEnd
   (zlib checks that it hasn't moved). */
#ifndef LENDLE_STUBS_ZLIB_H
#define LENDLE_STUBS_ZLIB_H
#include <zlib.h>
#include <lendle.h>

/* What follows only borrows its pointer arguments, unless annotated. */
#pragma lendle borrows

int compress(Bytef *dest, uLongf *destLen, const Bytef *source, uLong sourceLen);
int compress2(Bytef *dest, uLongf *destLen, const Bytef *source, uLong sourceLen, int level);
int uncompress(Bytef *dest, uLongf *destLen, const Bytef *source, uLong sourceLen);
int uncompress2(Bytef *dest, uLongf *destLen, const Bytef *source, uLong *sourceLen);

int deflateInit_(z_streamp strm, int level, const char *version, int stream_size);
int deflateInit2_(z_streamp strm, int level, int method, int windowBits, int memLevel,
                  int strategy, const char *version, int stream_size);
int deflate(z_streamp strm, int flush);
int deflateEnd(z_streamp strm);
int inflateInit_(z_streamp strm, const char *version, int stream_size);
int inflateInit2_(z_streamp strm, int windowBits, const char *version, int stream_size);
int inflate(z_streamp strm, int flush);
int inflateEnd(z_streamp strm);

/* a gzip file: gzclose frees it, whatever it returns */
struct gzFile_s *own gzopen(const char *path, const char *mode);
struct gzFile_s *own gzdopen(int fd, const char *mode);
int gzclose(struct gzFile_s *own file);
int gzread(gzFile file, voidp buf, unsigned len);
int gzwrite(gzFile file, voidpc buf, unsigned len);
int gzputs(gzFile file, const char *s);
char *gzgets(gzFile file, char *buf, int len);
int gzprintf(gzFile file, const char *format, ...);
const char *gzerror(gzFile file, int *errnum);

#endif
