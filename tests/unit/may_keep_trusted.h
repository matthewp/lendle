// Another library's header: may_keep.c says its functions only borrow
// (#pragma lendle borrows "may_keep_trusted.h").
#pragma once
#pragma clang system_header

struct tz;
int tz_inflate(struct tz *z, unsigned char *out, unsigned long n);
int tz_ctl(struct tz *z, int op, ...);
