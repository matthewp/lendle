// Bounds checking (on by default): indexing and pointer arithmetic only
// in a slice type's own functions (slice_impl), constant indexes into
// arrays of a known size (counting loops: bounds_loops.c), and a slice
// type's pointer and length set only by its own functions. Subtracting
// two pointers is fine. README, "Bounds and slice types".
#include <ctype.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

struct ints {
  int *own ptr;
  size_t len;
} slice(ptr, len);

struct lifetimes(a) view {
  const int *ref(a) ptr;
  size_t len;
} slice(ptr, len);

typedef struct {
  char *own ptr;
  size_t n;
} slice(ptr, n) text;

struct pt { int x, y; };
struct pts {
  struct pt *own ptr;
  size_t len;
} slice(ptr, len);

struct node { struct node *raw next; int v; };
struct pkt { size_t len; unsigned char data[]; };
struct hack { size_t len; char data[1]; };
struct grid { int cells[3][4]; char name[8]; };
struct holder { struct ints in; int k; };
static int table[16];

// The type's own functions: indexing and arithmetic are theirs to check.
slice_impl(ints) int ints_get(const struct ints *s, size_t i) {
  if (i >= s->len)
    abort();
  return s->ptr[i];
}

slice_impl(ints) void ints_set(struct ints *s, size_t i, int v) {
  if (i >= s->len)
    abort();
  *(s->ptr + i) = v;
}

slice_impl(ints) int ints_sum_raw(const struct ints *s) {
  int t = 0;
  const int *end = s->ptr + s->len;
  for (const int *p = s->ptr; p < end; p++)
    t += *p;
  return t;
}

slice_impl(ints) void ints_init(struct ints *uninit s, int *own p, size_t n) {
  s->ptr = p;
  s->len = n;
}

slice_impl(ints) void ints_take(struct ints *s) {
  s->len--;
  s->len += 0;
  size_t *lp = &s->len;
  *lp = 0;
}

slice_impl(struct view) struct view view_of(const int *p, size_t n) {
  struct view v = {p, n};
  return v;
}

slice_impl(text) char text_at(const text *t, size_t i) {
  if (i >= t->n)
    abort();
  return t->ptr[i];
}

// two types at once; another type's fields are still not its to set
slice_impl(ints, view) void both(struct ints *s, struct view *v) {
  s->len = 0;
  v->len = 0;
}

slice_impl(ints) void not_mine(struct view *v, text *t) {
  v->len = 0; // expect-error: 'v->len' is the length of slice type 'struct view'
  t->n = 1; // expect-error: 't->n' is the length of a slice type
  (void)v->ptr[1]; // (trusted for indexing, whatever the pointer)
}

// Pointers: indexing and arithmetic need a slice type.
int pointers(int *p, const int *q, size_t i, struct pt *sp) {
  int t = 0;
  t += p[i]; // expect-error: indexing 'p' needs a slice type
  t += p[0];
  t += *p;
  t += sp->x;
  t += *(p + 1); // expect-error: pointer arithmetic on 'p' needs a slice type
  t += *(1 + p); // expect-error: pointer arithmetic on 'p'
  t += (int)(p - q); // (reads no memory)
  int *r = p - 1; // expect-error: pointer arithmetic on 'p'
  (void)r;
  p++; // expect-error: pointer arithmetic on 'p'
  --p; // expect-error: pointer arithmetic on 'p'
  p += 2; // expect-error: pointer arithmetic on 'p'
  p -= i; // expect-error: pointer arithmetic on 'p'
  p += 0;
  int *e = &p[3]; // expect-error: indexing 'p' needs a slice type
  (void)e;
  t += q[i]; // expect-error: indexing 'q' needs a slice type
  // (one error for one expression)
  t += *(p + i + 1); // expect-error: pointer arithmetic on 'p'
  t += (p + 1)[i]; // expect-error: pointer arithmetic on 'p'
  t += (int)(p + 1 - q); // expect-error: pointer arithmetic on 'p'
  return t;
}

// Raw pointers: arithmetic is allowed, as it always was; dereferencing
// still needs unsafe.
int raws(struct node *raw r, struct node *raw s) {
  struct node *raw n = r + 1;
  n++;
  int d = (int)(s - r);
  (void)n;
  d += r[1].v; // expect-error: [raw-deref]
  unsafe d += r[1].v;
  return d;
}

// Arrays of a known size: a constant index below the size.
int arrays(size_t i, struct grid *g, int (*pa)[4], size_t n, struct pkt *pk, struct hack *h) {
  int a[8] = {0};
  int t = a[0] + a[7];
  t += a[8]; // expect-error: index 8 is out of bounds: 'a' has 8 elements
  t += a[-1]; // expect-error: index -1 is out of bounds
  t += a[i]; // expect-error: index into 'a' (8 elements) isn't a constant
  t += *(a + 3);
  t += *(a + 8); // expect-error: offset 8 is out of bounds
  int *m = &a[2];
  (void)m;
  t += g->cells[2][3];
  t += g->cells[3][0]; // expect-error: index 3 is out of bounds: 'g->cells' has 3 elements
  t += g->cells[0][i]; // expect-error: index into 'g->cells[]' (4 elements)
  t += g->name[7];
  t += table[15] + table[sizeof table / sizeof table[0] - 1];
  t += table[16]; // expect-error: index 16 is out of bounds: 'table' has 16 elements
  t += (*pa)[3];
  t += "abc"[3];
  t += "abc"[i]; // expect-error: index into '"..."' (4 elements) isn't a constant
  int v[n];
  v[0] = 1; // expect-error: indexing 'v' needs a slice type
  t += v[0]; // expect-error: indexing 'v' needs a slice type
  t += pk->data[0]; // expect-error: indexing 'pk->data' needs a slice type
  t += h->data[0];
  t += h->data[1]; // expect-error: index 1 is out of bounds: 'h->data' has 1 element
  return t;
}

// A slice type's pointer is its own functions' to index, offset and
// dereference; its pointer and length are theirs to set.
int outside(struct ints *s, struct pts *ps, int *own p, size_t i, struct holder *h) {
  int t = ints_get(s, i);
  t += s->ptr[i]; // expect-error: 's->ptr' is the pointer of slice type 'struct ints'
  t += s->ptr[0]; // expect-error: 's->ptr' is the pointer of slice type 'struct ints'
  t += *s->ptr; // expect-error: 's->ptr' is the pointer of slice type 'struct ints'
  t += *(s->ptr + 1); // expect-error: 's->ptr' is the pointer of slice type 'struct ints'
  t += ps->ptr->x; // expect-error: 'ps->ptr' is the pointer of slice type 'struct pts'
  t += (int)s->len;
  memset(s->ptr, 0, s->len * sizeof *s->ptr); // (not checked: a pointer and a length passed apart)
  s->len = 100; // expect-error: 's->len' is the length of slice type 'struct ints'
  s->len++; // expect-error: 's->len' is the length of slice type 'struct ints'
  s->len -= 1; // expect-error: 's->len' is the length of slice type 'struct ints'
  s->ptr++; // expect-error: 's->ptr' is the pointer of slice type 'struct ints' // expect-error: cannot advance owned pointer
  s->ptr += 1; // expect-error: 's->ptr' is the pointer of slice type 'struct ints' // expect-error: cannot advance owned pointer
  size_t *lp = &s->len; // expect-error: 's->len' is the length of slice type 'struct ints'
  (void)lp;
  h->in.len = 0; // expect-error: 'h->in.len' is the length of slice type 'struct ints'
  free(s->ptr);
  s->ptr = p; // expect-error: 's->ptr' is the pointer of slice type 'struct ints'
  return t;
}

void views(const int *p, size_t n, struct view w) {
  struct view a = {p, n}; // expect-error: 'ptr' is the pointer of slice type 'struct view' // expect-error: 'len' is the length of slice type 'struct view'
  struct view b = {0};
  struct view c = {NULL, 0};
  struct view d = {.len = 0};
  struct view e = w;
  struct view f = view_of(p, n);
  struct view g[2] = {{0}, {.len = 5}}; // expect-error: 'len' is the length of slice type 'struct view'
  struct view h = (struct view){p, 0}; // expect-error: 'ptr' is the pointer of slice type 'struct view'
  (void)a, (void)b, (void)c, (void)d, (void)e, (void)f, (void)g, (void)h;
}

// unsafe before a statement vouches for it, and so does a block.
int vouched(int *p, size_t i, struct ints *s) {
  int t = 0;
  unsafe t += p[i];
  unsafe t += s->ptr[i];
  unsafe s->len = 0;
  unsafe {
    p++;
    t += *(s->ptr + 1);
  }
  t += p[i]; // expect-error: indexing 'p' needs a slice type
  return t;
}

// A system header's macros are trusted, like its functions; a project's
// own are checked.
#define AT(p, i) ((p)[i])
int macros(int c, const char *s, size_t i) {
  int t = isdigit(c) + isalpha((unsigned char)AT(s, 0));
  t += AT(s, i); // expect-error: indexing 's' needs a slice type
  t += isdigit(s[i]); // expect-error: indexing 's' needs a slice type
  return t;
}

// Errors come out in source order (the runner checks), however the
// checker meets them: a ?: puts the blocks after it first, as musl's
// isdigit does to macros() above.
#define DIGIT(a) (0 ? 0 : ((unsigned)(a) - '0') < 10)
int macro_order(const char *s, size_t i) {
  int t = AT(s, i); // expect-error: indexing 's' needs a slice type
  t += DIGIT(s[i]); // expect-error: indexing 's' needs a slice type
  t += i ? s[1] : 0; // expect-error: indexing 's' needs a slice type
  return t;
}
