// 'region as an implicit lifetime parameter of every function (gap c12).
//
// Region memory a parameter's struct reaches belongs to the function's own
// 'region, like a hidden Rust generic 'r with a placeholder loan:
//
//   * 'static outlives 'region, not the reverse: it can't go in a 'static
//     place;
//   * it can be returned as 'region;
//   * it can be returned under the lifetime of a parameter that reaches it
//     (Rust's implied bound: p: &'a T<'r> gives 'r: 'a), and the caller
//     then counts the result as borrowing its current region too.
//
// At a call, the callee's 'region is the caller's current region: the
// innermost region open there, else the caller's own 'region. A region
// opened in a function is shorter than its 'region: its memory can't be
// returned or stored where the caller can see it, while memory read out
// of the parameters (the outer region) may leave.
#include <stddef.h>
#include "lendle.h"

// (not a bounds test: its indexing and pointer arithmetic go unchecked)
#pragma lendle no_bounds

region_mark size_t cg_mark(void);
region_release void cg_release(size_t mark);
char *mut(region) cg_sprintf(const char *fmt, ...);
void use(const char *s);

typedef struct { const char *ref(region) name; } pr;
typedef struct node node;
struct node {
  const char *ref(region) key;
  node *mut(region) *own kids; // region pointers in an owned array
  int n;
};
typedef struct { char tag; char *ref(region) data; } cell;
typedef struct { cell *mut(region) cells; int n; } rows;
typedef struct lifetimes(a) { const char *ref(a) p; const char *ref(region) err; } parser;

static const char *ref(static) saved;
static const char *ref(region) last;
pr global_pr;

// --- field reads -----------------------------------------------------------

void to_static(const pr *p) {
  saved = p->name; // expect-error: a 'static' borrow is needed here, but this one has lifetime 'region'
}

void to_static_local(const pr *p) {
  const char *s = p->name;
  const char *ref(static) keep = s; // expect-error: a 'static' borrow is needed here, but this one has lifetime 'region'
  use(keep);
}

void to_region_global(const pr *p) { last = p->name; } // the caller's region: fine

const char *ref(region) as_region(const pr *p) { return p->name; }
const char *as_struct_lt(const pr *p) { return p->name; } // 'region outlives *p
lifetimes(a) const char *ref(a) as_named(const pr *ref(a) p) { return p->name; }

lifetimes(a, b) const char *ref(a) as_other(const char *ref(a) s, const pr *ref(b) p) {
  if (*s)
    return s;
  return p->name; // expect-error: returned borrow has lifetime 'region' but the signature promises 'a'
}

const char *ref(static) as_static(const pr *p) {
  return p->name; // expect-error: returned borrow has lifetime 'region' but the signature promises 'static'
}

// a fresh allocation in the caller's region, under the struct's lifetime
const char *fresh_as_struct_lt(const pr *p) { return *p->name ? p->name : cg_sprintf("x"); }
// ...but not without a parameter that reaches region memory (c03)
const char *fresh_as_str_lt(const char *s) {
  return *s ? s : cg_sprintf("x"); // expect-error: returned borrow has lifetime 'region' but the signature promises '_'
}

// region pointers in an owned array, and nested structs
node *mut(region) kid(node *n, int i) { return i < n->n ? n->kids[i] : NULL; }
node *mut(region) find(node *n, const char *k) {
  for (int i = 0; i < n->n; i++)
    if (*n->kids[i]->key == *k)
      return n->kids[i];
  return NULL;
}
const char *ref(region) grandkid_key(node *n) { return n->kids[0]->kids[0]->key; }
void grandkid_static(node *n) {
  saved = n->kids[0]->key; // expect-error: a 'static' borrow is needed here, but this one has lifetime 'region'
}

// the address of region memory
cell *mut(region) cell_at(rows *r, int i) { return &r->cells[i]; }
char *ref(region) cell_data(rows *r, int i) { return r->cells[i].data; }
cell *ref(static) cell_static(rows *r, int i) {
  return &r->cells[i]; // expect-error: returned borrow has lifetime 'region' but the signature promises 'static'
}

// a field with another lifetime holds that lifetime's loans, not 'region
void restore(parser *ps) {
  const char *save = ps->p;
  ps->p = save;
  last = ps->err;
}

// --- callers ---------------------------------------------------------------

void caller_struct_lt(void) {
  size_t m = cg_mark();
  pr x = {cg_sprintf("a")};
  const char *n = as_struct_lt(&x);
  cg_release(m); // expect-error: region released while 'n' still points into it
  use(n);
}

void caller_region(void) {
  size_t m = cg_mark();
  pr x = {cg_sprintf("a")};
  const char *n = as_region(&x);
  cg_release(m); // expect-error: region released while 'n' still points into it
  use(n);
}

void caller_ok(void) {
  size_t m = cg_mark();
  pr x = {cg_sprintf("a")};
  use(as_region(&x));
  use(as_struct_lt(&x));
  cg_release(m);
}

// no region open: the callee's 'region is this function's own
const char *ref(region) forward(const pr *p) { return as_region(p); }
const char *forward_struct_lt(const pr *p) { return as_struct_lt(p); }
lifetimes(a) const char *ref(a) forward_bad(const char *ref(a) s, const pr *p) {
  (void)s;
  return as_region(p); // expect-error: returned borrow has lifetime 'region' but the signature promises 'a'
}
void forward_static(const pr *p) {
  saved = as_struct_lt(p); // expect-error: a 'static' borrow is needed here, but this one has lifetime '_'
  saved = as_region(p); // expect-error: a 'static' borrow is needed here, but this one has lifetime 'region'
}

// --- through several levels ------------------------------------------------

void set_name(pr *p, const char *ref(region) n) { p->name = n; }
void copy_name(pr *dst, const pr *src) { dst->name = src->name; }
void set_twice(pr *p, const char *ref(region) n) { set_name(p, n); }
const char *ref(region) level3(const pr *p) { return forward(p); }

void levels_ok(pr *p, const pr *q) {
  set_twice(p, q->name);
  copy_name(p, q);
  set_name(p, cg_sprintf("x")); // no region open: the caller's region
  use(level3(q));
}

void levels_local(void) {
  size_t m = cg_mark();
  pr x;
  set_twice(&x, cg_sprintf("x"));
  const char *ref(region) n = level3(&x);
  use(n);
  cg_release(m); // expect-error: region released while 'x' still points into it
  use(x.name);
}

void levels_copy(const pr *q) {
  size_t m = cg_mark();
  pr x = {cg_sprintf("tmp")};
  pr y;
  copy_name(&y, &x);
  cg_release(m); // expect-error: region released while 'y' still points into it
  use(y.name);
  use(q->name);
}

// --- nested regions --------------------------------------------------------

const char *ref(region) inner_escape(pr *p) {
  size_t m = cg_mark();
  const char *outer = p->name;
  char *tmp = cg_sprintf("%s!", outer);
  use(tmp);
  cg_release(m);
  return outer; // outer region memory leaves: fine
}

const char *ref(region) inner_returned(void) {
  size_t m = cg_mark();
  char *tmp = cg_sprintf("t");
  cg_release(m); // expect-error: region released while 'tmp' still points into it
  return tmp;    // expect-error: returning memory from a region opened in this function
}

void inner_stored(pr *p) {
  size_t m = cg_mark();
  p->name = cg_sprintf("t"); // expect-error: storing memory from a region opened in this function where the caller can see it
  cg_release(m);
}

void inner_stored_alias(pr *p) {
  pr *w = p;
  size_t m = cg_mark();
  w->name = cg_sprintf("t"); // expect-error: storing memory from a region opened in this function where the caller can see it
  cg_release(m);
}

void inner_global(void) {
  size_t m = cg_mark();
  last = cg_sprintf("t"); // expect-error: storing memory from a region opened in this function where the caller can see it
  global_pr.name = cg_sprintf("u"); // expect-error: storing memory from a region opened in this function where the caller can see it
  cg_release(m);
}

void inner_through_call(pr *p) {
  size_t m = cg_mark();
  set_name(p, cg_sprintf("t")); // expect-error: storing memory from a region opened in this function where the caller can see it
  cg_release(m);
}

void inner_struct_copy(pr *p) {
  size_t m = cg_mark();
  pr x = {cg_sprintf("t")};
  *p = x; // expect-error: storing memory from a region opened in this function where the caller can see it
  cg_release(m);
}

// a struct result holds memory of the callee's 'region: the current one
pr make_pr(void) {
  pr x = {cg_sprintf("a")};
  return x;
}

void struct_result(void) {
  pr a = make_pr(); // this function's own region
  size_t m = cg_mark();
  pr b = make_pr();
  use(b.name);
  cg_release(m);
  use(a.name);
  m = cg_mark();
  pr c = make_pr();
  cg_release(m); // expect-error: region released while 'c' still points into it
  use(c.name);
}

void outer_stored(pr *p, const pr *q) {
  size_t m = cg_mark();
  p->name = q->name; // outer region memory: fine
  // (set_name may also allocate from its own 'region, which is the
  // current one here, and store that in p: h42)
  set_name(p, q->name); // expect-error: storing memory from a region opened in this function where the caller can see it
  use(cg_sprintf("t"));
  cg_release(m);
}

void two_levels(pr *p) {
  size_t m1 = cg_mark();
  pr a = {cg_sprintf("a")};
  size_t m2 = cg_mark();
  pr b = {cg_sprintf("b")};
  use(as_region(&b));
  cg_release(m2);
  use(as_region(&a)); // a is in m1, still open
  use(p->name);
  const char *n = as_struct_lt(&a);
  cg_release(m1); // expect-error: region released while 'n' still points into it
  use(n);
}

void two_levels_bad(void) {
  size_t m1 = cg_mark();
  size_t m2 = cg_mark();
  pr b = {cg_sprintf("b")};
  cg_release(m2); // expect-error: region released while 'b' still points into it
  use(b.name);
  cg_release(m1);
}

// --- mark/release in a loop (cgull's connection loop) ----------------------

void per_request(const pr *conf, int n) {
  for (int i = 0; i < n; i++) {
    size_t m = cg_mark();
    pr req = {cg_sprintf("%d", i)};
    use(as_region(&req));
    use(as_region(conf)); // the outer region, from the parameter
    cg_release(m);
  }
}

void per_request_keep(int n) {
  const char *first = NULL;
  for (int i = 0; i < n; i++) {
    size_t m = cg_mark();
    pr req = {cg_sprintf("%d", i)};
    if (!first)
      first = as_region(&req);
    cg_release(m); // expect-error: region released while 'first' still points into it
  }
  use(first);
}

void per_request_outer(const pr *conf, int n) {
  const char *name = NULL;
  for (int i = 0; i < n; i++) {
    size_t m = cg_mark();
    name = conf->name;
    use(cg_sprintf("%s", name));
    cg_release(m);
  }
  use(name);
}

// --- function pointers -----------------------------------------------------

typedef const char *ref(region) (*getter)(const pr *p);
typedef const char *(*getter_lt)(const pr *p);

const char *ref(region) via_ptr(getter g, const pr *p) { return g(p); }
const char *via_ptr_lt(getter_lt g, const pr *p) { return g(p); }

void fnptr_callers(const pr *q) {
  getter g = as_region;
  getter_lt h = as_struct_lt;
  size_t m = cg_mark();
  pr x = {cg_sprintf("a")};
  const char *a = g(&x);
  const char *b = h(&x);
  use(via_ptr(g, q));
  cg_release(m); // expect-error: region released while 'a' still points into it
  use(a);
  use(b);
}

void fnptr_static(getter g, const pr *p) {
  saved = g(p); // expect-error: a 'static' borrow is needed here, but this one has lifetime 'region'
}
