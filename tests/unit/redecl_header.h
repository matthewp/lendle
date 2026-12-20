// The header half of redecl_header.c.
#pragma once
#include <stddef.h>
#include "lendle.h"

struct fetch;
void set_body(struct fetch *f, const char *data, size_t n); // expect-error: this declaration of 'set_body' doesn't have the annotations of its definition
char *own make(size_t n);
const char *name_of(const struct fetch *f);
void forward(char *p); // expect-error: this declaration of 'forward' doesn't have the annotations of its definition
