// f21 FIXED (was a false positive): an arena may be kept in a local or a
// local struct's field (`const struct arena *ref(region)`), as it may be
// passed to an arena parameter: the holder borrows it like any borrow, and
// region memory read from such a struct, or allocated through it by a
// callee, borrows the arena too, so none of it outlives the arena.
// Building the context in a helper (storing an arena parameter) is still
// refused: the contract can't say the struct now borrows the arena.
//
// f21 FALSE POSITIVE (as found, in the h43 / f13 fix): the arena rule is by type,
// but it is applied to `ref(region)` *parameters* only. f13 made a local
// arena acceptable for `const struct arena *ref(region) a`; the same
// pointer kept in a `ref(region)` field or local is still "region memory",
// and a local is refused there. That rules out the most common way arenas
// are passed around: a context struct that holds the arena pointer
// (`ctx->arena`), with the arena itself in main's frame or a request
// object. The callee side works (allocating from `c->arena` gives region
// memory); it is building the context that fails.
// Writing the field `struct arena *own arena` or leaving it unannotated
// doesn't help: then what is allocated from it borrows the context under
// an elided lifetime and can't go into a `ref(region)` field or result.
// Rust: struct Ctx<'r> { arena: &'r Arena, who: Person<'r> } with a
// local arena is accepted, and using `who` after the arena is gone is
// E0597 / E0505 (the checker's own "cannot free 'a.base' because it is
// borrowed" shows it has the loan it needs).
// Matrix: no arena row (see h62). The row "a local arena is accepted"
// needs every place kind the pointer can be put in: parameter (works),
// struct field, local variable, global, array element.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

struct arena {
  char *own base;
  size_t used, cap;
};
char *mut(region) arena_strdup(const struct arena *ref(region) a, const char *s);

typedef struct {
  const char *ref(region) name;
} person;

struct ctx {
  const struct arena *ref(region) arena; // where everything in this context is allocated
  person who;
};

// allocating through the context: fine
void ctx_set_name(struct ctx *c, const char *name) { c->who.name = arena_strdup(c->arena, name); }
const char *ref(region) ctx_label(struct ctx *c, int id) {
  return arena_strdup(c->arena, id ? "user" : "root");
}

// the arena as a parameter: a local one is accepted (f13)
static void by_parameter(void) {
  struct arena a = {malloc(64), 0, 64};
  if (!a.base)
    return;
  puts(arena_strdup(&a, "parameter"));
  free(a.base);
}

// the arena in a context: refused
static void by_context(void) {
  struct arena a = {malloc(64), 0, 64};
  if (!a.base)
    return;
  struct ctx c = {&a, {NULL}};
  ctx_set_name(&c, "context");
  puts(c.who.name);
  puts(ctx_label(&c, 1));
  free(a.base);
}

// ...and in a local variable
static void by_local(void) {
  struct arena a = {malloc(64), 0, 64};
  if (!a.base)
    return;
  const struct arena *ref(region) ap = &a;
  puts(arena_strdup(ap, "local"));
  free(a.base);
}


// What is allocated from a context's arena, or kept from it, can't
// outlive the arena; nor can the context go where the caller sees it.
static void copy_name(void) {
  struct arena a = {malloc(64), 0, 64};
  if (!a.base)
    return;
  struct ctx c = {&a, {NULL}};
  ctx_set_name(&c, "x");
  const char *n = c.who.name;
  free(a.base); // expect-error: cannot free 'a.base' because it is borrowed
  puts(n);
}
static void label_after(void) {
  struct arena a = {malloc(64), 0, 64};
  if (!a.base)
    return;
  struct ctx c = {&a, {NULL}};
  const char *l = ctx_label(&c, 1);
  free(a.base); // expect-error: cannot free 'a.base' because it is borrowed
  puts(l);
}
const char *ref(region) leak(void) {
  struct arena a = {malloc(64), 0, 64};
  struct ctx c = {&a, {NULL}};
  return ctx_label(&c, 0); // expect-error: returning a reference to local variable 'a' // expect-error: 'a.base' leaks
}
static void local_after(void) {
  struct arena a = {malloc(64), 0, 64};
  if (!a.base)
    return;
  const struct arena *ref(region) ap = &a;
  const char *s = arena_strdup(ap, "x");
  free(a.base); // expect-error: cannot free 'a.base' because it is borrowed
  puts(s);
}
void visible(struct ctx *c) {
  struct arena a = {malloc(64), 0, 64};
  c->arena = &a; // expect-error: a 'region' borrow is needed here, but this one borrows local variable 'a'
  free(a.base);
}
static void ctx_used_after(void) {
  struct arena a = {malloc(64), 0, 64};
  if (!a.base)
    return;
  struct ctx c = {&a, {NULL}};
  ctx_set_name(&c, "x");
  free(a.base); // expect-error: cannot free 'a.base' because it is borrowed
  puts(c.who.name);
}

int main(void) {
  by_parameter();
  by_context();
  by_local();
  return 0;
}

// --- a bump allocator so the case runs (trusted: body not checked)
unsafe char *mut(region) arena_strdup(const struct arena *ref(region) a, const char *s) {
  struct arena *w = (struct arena *)a;
  size_t n = strlen(s) + 1;
  if (w->used + n > w->cap)
    abort();
  char *p = w->base + w->used;
  memcpy(p, s, n);
  w->used += n;
  return p;
}
