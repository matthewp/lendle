// A library header in a system directory, for the m* cases: lendle has no
// contract for these (they are modelled on a common HTTP client library).
#pragma once
#pragma clang system_header

typedef void HANDLE;
enum { OPT_URL = 1, OPT_POSTFIELDS = 2, OPT_WRITEDATA = 3, OPT_TIMEOUT = 4 };
HANDLE *h_init(void);
int h_setopt(HANDLE *h, int opt, ...);
int h_perform(HANDLE *h);
void h_cleanup(HANDLE *h);
char *h_escape(HANDLE *h, const char *s, int n);
void h_free(void *p);
void h_set_label(HANDLE *h, const char *label);
