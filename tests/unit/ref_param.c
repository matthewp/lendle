// ref(p) / mut(p): a borrow tied to what parameter p points to, also when
// p is own (a cursor into a buffer the call takes and gives back).
// ref(return) / mut(return) on what an out-parameter points to: a borrow
// of the result. ref(p, return) on an in/out cursor: in, a borrow of what
// p points to; out, a borrow of the result.
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

// (not a bounds test: its indexing and pointer arithmetic go unchecked)
#pragma lendle no_bounds

void use(const unsigned char *p);
unsigned char *own bk_new(void);
void bk_free(unsigned char *own bk);
unsigned char *bk_first(unsigned char *ref(_) bk);
unsigned char *bk_next(unsigned char *ref(_) bk, unsigned char *ref(bk) p);
unsigned char *own bk_insert(unsigned char *own bk, unsigned char *ref(bk) p,
                             unsigned char *ref(return) *uninit newp);
unsigned char *own bk_delete(unsigned char *own bk, unsigned char *ref(bk) p,
                             unsigned char *ref(return) *uninit newp);
unsigned char *own bk_replace(unsigned char *own bk, unsigned char *ref(bk, return) *p);
unsigned char *own bk_take(unsigned char *own bk, unsigned char *ref(_) p);
void bk_set(unsigned char *bk, const unsigned char *ref(bk) p);

// ---- callers

void walk(void) {
  unsigned char *bk = bk_new();
  unsigned char *p = bk_first(bk);
  p = bk_next(bk, p);
  bk = bk_insert(bk, p, &p);
  use(p);
  bk = bk_delete(bk, p, &p);
  use(p);
  bk = bk_replace(bk, &p);
  use(p);
  bk_free(bk);
}

void old_cursor(void) {
  unsigned char *bk = bk_new();
  unsigned char *p = bk_first(bk);
  unsigned char *q = p;
  bk = bk_insert(bk, p, &p); // expect-error: cannot move out of 'bk' because it is borrowed
  use(q);
  bk_free(bk);
}

void untied_cursor(void) {
  unsigned char *bk = bk_new();
  unsigned char *p = bk_first(bk);
  bk = bk_take(bk, p); // expect-error: cannot move out of 'bk' because it is borrowed
  bk_free(bk);
}

void after_free(void) {
  unsigned char *bk = bk_new();
  unsigned char *p = bk_first(bk);
  bk = bk_insert(bk, p, &p);
  bk_free(bk); // expect-error: cannot move out of 'bk' because it is borrowed
  use(p);
}

void result_dropped(void) {
  unsigned char *bk = bk_new();
  unsigned char *p = bk_first(bk);
  bk_free(bk_insert(bk, p, &p)); // expect-error: [untracked-place]
}

void shared_tie(void) {
  unsigned char *bk = bk_new();
  unsigned char *p = bk_first(bk);
  bk_set(bk, p);
  bk_free(bk);
}

// ---- callees

unsigned char *own ins(unsigned char *own bk, unsigned char *ref(bk) p,
                       unsigned char *ref(return) *uninit newp) {
  size_t off = (size_t)(p - bk);
  unsigned char *nlp = realloc(bk, 100);
  if (!nlp) abort();
  bk = nlp;
  *newp = bk + off;
  return bk;
}

unsigned char *own fwd(unsigned char *own bk, unsigned char *ref(bk) p,
                       unsigned char *ref(return) *uninit newp) {
  return bk_insert(bk, p, newp);
}

unsigned char *own fwd2(unsigned char *own bk, unsigned char *ref(bk) p,
                        unsigned char *ref(return) *uninit newp) {
  bk = bk_insert(bk, p, newp);
  return bk;
}

unsigned char *own stale_param(unsigned char *own bk, unsigned char *ref(bk) p) {
  unsigned char *n = realloc(bk, 100); // expect-error: cannot move out of 'bk' because it is borrowed
  if (!n) abort();
  use(p);
  return n;
}

unsigned char *own out_old_buffer(unsigned char *own bk, unsigned char *ref(return) *uninit newp) {
  *newp = bk + 1;
  unsigned char *n = realloc(bk, 100); // expect-error: cannot move out of 'bk' because it is borrowed
  if (!n) abort();
  return n; // expect-error: '*newp' borrows from 'bk', which this return doesn't return
}

unsigned char *own out_other_owner(unsigned char *own bk, unsigned char *ref(return) *uninit newp) {
  unsigned char *o = bk_new();
  *newp = o + 1;
  bk_free(o); // expect-error: cannot move out of 'o' because it is borrowed
  return bk; // expect-error: '*newp' borrows from 'o', which this return doesn't return
}

unsigned char *own out_other_param(unsigned char *own bk, unsigned char *ref(_) q,
                                   unsigned char *ref(return) *uninit newp) {
  *newp = q; // expect-error: has lifetime '_' but the pointer it points to has lifetime 'return'
  return bk;
}

void write_owner(unsigned char *bk, const unsigned char *ref(bk) p) {
  bk[0] = 1; // expect-error: cannot assign to '*bk' because it is borrowed
  use(p);
}

// ---- in/out cursors

unsigned char *bk_replace(unsigned char *bk, unsigned char **p) {
  return bk_insert(bk, *p, p);
}

unsigned char *own keep(unsigned char *own bk, unsigned char *ref(bk, return) *p) {
  use(*p);
  return bk;
}

unsigned char *own moved(unsigned char *own bk, unsigned char *ref(bk, return) *p) {
  size_t off = (size_t)(*p - bk);
  *p = NULL;
  unsigned char *n = realloc(bk, 50);
  if (!n) abort();
  *p = n + off;
  return n;
}

unsigned char *own left_behind(unsigned char *own bk, unsigned char *ref(bk, return) *p) {
  unsigned char *n = realloc(bk, 50); // expect-error: cannot move out of 'bk' because it is borrowed
  if (!n) abort();
  return n; // expect-error: '*p' borrows from 'bk', which this return doesn't return
}

// ---- a borrowed result, a struct out-parameter, mut(return)

lifetimes(a) const char *ref(a) find(const char *ref(a) s, const char *ref(return) *uninit end) {
  *end = s + 1;
  return s;
}

struct lifetimes(a) view { const char *ref(a) s; int n; };

char *own fill(const char *src, struct LT(view, return) *uninit v) {
  char *b = malloc(10);
  if (!b) abort();
  b[0] = src[0];
  v->s = b;
  v->n = 1;
  return b;
}

void use_view(void) {
  struct view v;
  char *b = fill("x", &v);
  use((const unsigned char *)v.s);
  free(b); // expect-error: cannot free 'b' because it is borrowed
  use((const unsigned char *)v.s);
}

char *own mk2(char *mut(return) *uninit cur);

void use_mut(void) {
  char *c;
  char *b = mk2(&c);
  use((const unsigned char *)b); // expect-error: cannot borrow '*b' as shared because it is also borrowed as mutable
  c[0] = 1;
  free(b);
}

// ---- the context object: only a shared tie lets the field go along

struct ctx { char *own x; };
void ctx_mut(struct ctx *d, char *mut(d) x);
void ctx_ref(struct ctx *d, const char *ref(d) x);

void context(struct ctx *d) {
  ctx_mut(d, d->x); // expect-error: cannot borrow '*d' as mutable more than once in the same call // expect-error: cannot borrow '*d->x' as mutable more than once in the same call
  ctx_ref(d, d->x);
}

// ---- misuse of the annotation

const char *ref(_) no_result(const char *s, const char *t, const char *ref(return) *uninit end); // expect-error: 'end' can't borrow from the result // expect-error: cannot infer the lifetime of the borrow returned by 'no_result'

typedef unsigned char *own (*insf)(unsigned char *own bk, unsigned char *ref(bk) p,
                                   unsigned char *ref(return) *uninit newp);

void through_pointer(void) {
  insf f = ins; // expect-error: it ties borrows to its parameters or its result
  unsigned char *bk = bk_new(), *p = bk;
  bk = f(bk, p, &p); // expect-error: its parameter names aren't part of the type // expect-error: cannot move out of 'bk' because it is borrowed
  use(p);
  bk_free(bk);
}

// ---- a cursor local that is only read stays a shared borrow: &p given to
// a ref(return) out-parameter, and *p given to printf, don't make it
// mutable

int printf(const char *fmt, ...);

void read_only_cursor(void) {
  unsigned char *bk = bk_new();
  unsigned char *p = bk + 1;
  bk = bk_insert(bk, p, &p);
  printf("%c\n", *p);
  bk_free(bk);
}

void stale_start(void) {
  unsigned char *bk = bk_new();
  unsigned char *p = bk + 1;
  const unsigned char *start = bk;
  bk = bk_insert(bk, p, &p); // expect-error: cannot move out of 'bk' because it is borrowed
  printf("%c %s\n", *p, start);
  bk_free(bk);
}

// still mutable: a pointer given to printf may be written through (%n)
void printf_lends(void) {
  unsigned char *bk = bk_new();
  unsigned char *p = bk + 1;
  unsigned char *q = bk; // expect-error: cannot borrow 'bk[]' as mutable more than once at a time
  printf("%s %s\n", p, q);
  bk_free(bk);
}
