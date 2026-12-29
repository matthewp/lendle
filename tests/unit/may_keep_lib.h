// A library's header, as installed in a system directory: lendle has no
// contract for its functions (may_keep.c).
#pragma once
#pragma clang system_header

struct lib;
struct lib_opts { const char *name; int level; };
struct lib_point { int x, y; };
typedef void (*lib_cb)(void *ctx, char *buf);

struct lib *lib_open(const char *name);
void lib_close(struct lib *h);
void lib_set_buf(struct lib *h, char *buf);
void lib_set_name(struct lib *h, const char *name);
void lib_set_data(struct lib *h, const void *data, unsigned long n);
void lib_set_opts(struct lib *h, const struct lib_opts *o);
void lib_set_point(struct lib *h, const struct lib_point *p);
void lib_set_level(struct lib *h, int level);
void lib_on_event(struct lib *h, lib_cb cb, void *ctx);
int lib_read(struct lib *h, char *buf, unsigned long n, unsigned long *got);
int lib_setopt(struct lib *h, int opt, ...);
int lib_log(struct lib *h, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
char *lib_escape(struct lib *h, const char *s);
void lib_free(void *p);
void lib_fill(struct lib *h, char *buf, unsigned long n);
void lib_attach(struct lib *h, char *buf);
void lib_label(struct lib *h, const char *label);
int lib_ctl(struct lib *h, int op, ...);
char *lib_dup(struct lib *h, const char *s);
void lib_release(void *p);
