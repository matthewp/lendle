// f25 FIXED: a struct copied out of a shared borrow (`*dst = *src`, or
// memcpy from one) is a bitwise copy: nothing moves out of the source, and
// the destination's owned fields are the source's, not owners, so they are
// uninitialized until stores give them values of their own (the fix-up).
// A forgotten fix-up, a use of the copy, or copying over live owners is
// still an error (below).
//
// f25 FALSE POSITIVE: "copy the struct, then replace the owners": C's
// copy constructor.
//
//     *dst = *src;                       // all the plain fields at once
//     dst->name = strdup(src->name);     // then the ones that own
// lendle reads the struct assignment as a move of every owned field out
// of the (shared) source ("cannot move out of 'src->name', which is
// behind a shared reference") and the fix-up as an overwrite ("assigning
// to 'dst->name' leaks the owned pointer it held"). The memcpy spelling
// gets the second error only. Between the copy and the fix-up dst->name
// is an alias of src->name, not an owner, and it never escapes; the code
// is correct and common (config structs, option blocks, "dup" functions
// for anything with more than a few scalar fields).
// The way out is to copy the scalar fields one by one, which is the
// thing the idiom exists to avoid, or `unsafe`.
//
// Rust: struct update syntax, `Conf { name: src.name.clone(), path:
// src.path.clone(), ..*src }`, accepted when the remaining fields are
// Copy: the same "copy the rest, rebuild the owners".
// Matrix: `struct_copy__*` are moves. Missing: a struct copy out of a
// borrow whose owned fields are *all* overwritten before the copy is
// used or the function returns (dst uninit / fresh heap / local).
// Likely cause: core/analyze.c assign() for a struct value does the move
// eagerly, field by field, at the copy. Deferring it ("these fields of
// dst hold a bitwise copy of src's": a state between UNINIT and INIT
// that a store may overwrite without a leak and that may not be read,
// freed or left at exit) would accept the idiom and still catch a
// forgotten fix-up.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

struct conf {
  char *own name;
  char *own path;
  int port, flags, retries, timeout_ms;
};

static void conf_copy(struct conf *uninit dst, const struct conf *src) {
  *dst = *src;
  dst->name = src->name ? strdup(src->name) : NULL;
  dst->path = src->path ? strdup(src->path) : NULL;
}

static struct conf *own conf_dup(const struct conf *src) {
  struct conf *own c = malloc(sizeof *c);
  if (!c)
    return NULL;
  memcpy(c, src, sizeof *c);
  c->name = src->name ? strdup(src->name) : NULL;
  c->path = src->path ? strdup(src->path) : NULL;
  return c;
}

// accepted: field by field
static void conf_copy_fields(struct conf *uninit dst, const struct conf *src) {
  dst->port = src->port;
  dst->flags = src->flags;
  dst->retries = src->retries;
  dst->timeout_ms = src->timeout_ms;
  dst->name = src->name ? strdup(src->name) : NULL;
  dst->path = src->path ? strdup(src->path) : NULL;
}

static void conf_drop(struct conf *drop c) {
  free(c->name);
  free(c->path);
}

int main(void) {
  struct conf a = {strdup("a"), strdup("/tmp/a"), 80, 0, 3, 1000};
  struct conf b, d;
  conf_copy(&b, &a);
  conf_copy_fields(&d, &a);
  struct conf *own c = conf_dup(&a);
  if (c) {
    printf("%s %s %d / %s %d / %s %d\n", b.name, b.path, b.port, c->name, c->port, d.name, d.port);
    conf_drop(c);
    free(c);
  }
  conf_drop(&a);
  conf_drop(&b);
  conf_drop(&d);
  return 0;
}

// still errors
static void forgot(struct conf *uninit dst, const struct conf *src) {
  *dst = *src;
  dst->name = src->name ? strdup(src->name) : NULL;
} // expect-error: 'dst->path' is not initialized before returning, but 'dst' is an uninit parameter
static void use_copy(struct conf *uninit dst, const struct conf *src) {
  *dst = *src;
  free(dst->name); // expect-error: use of uninitialized owned pointer 'dst->name'
  dst->name = NULL;
  dst->path = NULL;
}
static void over_live(struct conf *dst, const struct conf *src) {
  *dst = *src; // expect-error: assigning to 'dst->name' leaks // expect-error: assigning to 'dst->path' leaks
  dst->name = NULL;
  dst->path = NULL;
}
