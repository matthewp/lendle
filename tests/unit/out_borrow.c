// Borrows handed back through out-parameters (gap c13). A parameter that
// points to a borrowed pointer, `T *ref(a) *out` (or an unannotated `T **`
// in checked code), is Rust's `&mut &'a T`: after the call the caller's
// pointer holds the loans of the arguments under 'a, or its old value
// (the callee may not write it). `T *ref(a) *uninit out` is out-only: the
// callee always sets it, so the old value is gone. Elided, *out's
// lifetime is a fresh one of its own (only what *out held, or 'static
// data, may go there), as in Rust.
#define _DEFAULT_SOURCE
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

// (not a bounds test: its indexing and pointer arithmetic go unchecked)
#pragma lendle no_bounds

region_mark size_t cg_mark(void);
region_release void cg_release(size_t mark);
char *mut(region) cg_sprintf(const char *fmt, ...);
void use(const char *s);

// ---------------------------------------------------------------------------
// The callee: *out = x must live for *out's lifetime

lifetimes(a) void get(const char *ref(a) *out, const char *ref(a) s) { *out = s; }
lifetimes(a, b) void get_bad(const char *ref(a) *out, const char *ref(b) s) {
  *out = s; // expect-error: borrow stored through an out-parameter has lifetime 'b' but the pointer it points to has lifetime 'a'
}
// elided: *out's pointer has a lifetime of its own
void get_elided(const char **out, const char *s) {
  *out = s; // expect-error: borrow stored through an out-parameter has lifetime '_' but the pointer it points to has lifetime '_'
}
void advance(const char **pp) { (*pp)++; }          // what *pp held: fine
void set_lit(const char **out) { *out = "literal"; } // 'static: fine
void set_local(const char **out) {
  char buf[4] = "x";
  *out = buf; // expect-error: storing a reference to local variable 'buf' where the caller can see it
}
// an array of pointers, out[k] = x
lifetimes(a) void fill(const char *ref(a) *out, const char *ref(a) s) { out[1] = s; }
lifetimes(a, b) void fill_bad(const char *ref(a) *out, const char *ref(b) s) {
  out[1] = s; // expect-error: borrow stored through an out-parameter has lifetime 'b' but the pointer it points to has lifetime 'a'
}
// passed on to another out-parameter
lifetimes(a) void fwd(const char *ref(a) *out, const char *ref(a) s) { get(out, s); }
lifetimes(a, b) void fwd_bad(const char *ref(a) *out, const char *ref(b) s) {
  get(out, s); // expect-error: borrow stored through an out-parameter has lifetime 'b' but the pointer it points to has lifetime 'a'
}
// ...through a local alias of out
lifetimes(a, b) void alias_bad(const char *ref(a) *out, const char *ref(b) s) {
  const char **w = out;
  *w = s; // expect-error: borrow stored through an out-parameter has lifetime 'b' but the pointer it points to has lifetime 'a'
}
void undeclared(const char *ref(zz) *out) { (void)out; } // expect-error: lifetime 'zz' is not declared
// a result read out of *pp: it borrows what *pp points to (two input
// lifetimes, so the result's must be named)
lifetimes(a) const char *ref(a) peek(const char *ref(a) *pp) { return *pp; }
const char *peek_elided(const char **pp) { return *pp; } // expect-error: cannot infer which parameter the pointer returned by 'peek_elided' borrows from: it has several

// ---------------------------------------------------------------------------
// The caller: its pointer takes the loans

void named(void) {
  char *own b = strdup("x");
  const char *s = NULL;
  get(&s, b);
  free(b); // expect-error: cannot free 'b' because it is borrowed
  use(s);
}

void named_ok(void) {
  char *own b = strdup("x");
  const char *s = NULL;
  get(&s, b);
  use(s);
  free(b);
}

// elided: s keeps only its own loans (advance can't store anything else)
void elided_ok(void) {
  char *own b = strdup("xy");
  const char *s = b;
  advance(&s);
  use(s);
  free(b);
  const char *t = NULL;
  set_lit(&t);
  use(t);
}

void elided_bad(void) {
  char *own b = strdup("xy");
  const char *s = b;
  advance(&s);
  free(b); // expect-error: cannot free 'b' because it is borrowed
  use(s);
}

// the input side: peek's result borrows what s points to
void input(void) {
  char *own b = strdup("x");
  const char *s = b;
  const char *t = peek(&s);
  free(b); // expect-error: cannot free 'b' because it is borrowed
  use(t);
}

void static_out(const char *ref(static) *out, const char *s) {
  *out = s; // expect-error: a 'static' borrow is needed here, but this one has lifetime '_'
}
void static_ok(const char *ref(static) *out) { *out = "x"; }
void static_caller(void) {
  const char *s = NULL;
  static_ok(&s);
  use(s);
}

// a field and an array element as the out pointer
struct lifetimes(a) view {
  const char *ref(a) p;
  size_t n;
};
void field(void) {
  char *own b = strdup("x");
  struct view v = {NULL, 0};
  get(&v.p, b);
  free(b); // expect-error: cannot free 'b' because it is borrowed
  use(v.p);
}
void element(void) {
  char *own b = strdup("x");
  const char *t[2] = {NULL, NULL};
  get(&t[1], b);
  free(b); // expect-error: cannot free 'b' because it is borrowed
  use(t[1]);
}

// through a local alias of the caller's pointer
void alias(void) {
  char *own b = strdup("x");
  const char *s = NULL;
  const char **pp = &s;
  get(pp, b);
  free(b); // expect-error: cannot free 'b' because it is borrowed
  use(s);
}

// ---------------------------------------------------------------------------
// Reassignment and loops

void reassign(void) {
  char *own b = strdup("x");
  const char *s = NULL;
  get(&s, b);
  use(s);
  s = "other"; // kills b's loan
  free(b);
  use(s);
}

// a plain out-parameter may leave the old value: both stay borrowed
void keeps_old(void) {
  char *own a = strdup("a");
  char *own b = strdup("b");
  const char *s = a;
  get(&s, b);
  free(a); // expect-error: cannot free 'a' because it is borrowed
  use(s);
  free(b);
}

// a fresh pointer per iteration: fine
void loop_fresh(int n) {
  for (int i = 0; i < n; i++) {
    char *own b = strdup("x");
    const char *s = NULL;
    get(&s, b);
    use(s);
    free(b);
  }
}

// one pointer across iterations: &s next time round may read last turn's
// value (Rust's &mut &'a T makes the borrow stick the same way)
void loop_carried(int n) {
  const char *s = "";
  for (int i = 0; i < n; i++) {
    char *own b = strdup("x");
    get(&s, b);
    use(s);
    free(b); // expect-error: cannot free 'b' because it is borrowed
  }
}

// ---------------------------------------------------------------------------
// Out-only: T *ref(a) *uninit out

lifetimes(a) void find(const char *ref(a) *uninit out, const char *ref(a) s) { *out = s + 1; }
lifetimes(a) void find_some(const char *ref(a) *uninit out, const char *ref(a) s, int k) {
  if (k)
    *out = s;
} // expect-error: '*out' is not initialized before returning, but 'out' is an uninit parameter
lifetimes(a) void find_or_null(const char *ref(a) *uninit out, const char *ref(a) s) {
  if (!out)
    return; // a null out has nothing to set
  *out = s;
}
lifetimes(a) void find_fwd(const char *ref(a) *uninit out, const char *ref(a) s) { find(out, s); }

// the old value is gone
void uninit_kills(void) {
  char *own a = strdup("a");
  char *own b = strdup("b");
  const char *s = NULL;
  find(&s, a);
  use(s);
  find(&s, b);
  free(a);
  use(s);
  free(b);
}

// ...so one pointer across iterations is fine
void uninit_loop(int n) {
  const char *s = "";
  for (int i = 0; i < n; i++) {
    char *own b = strdup("x");
    find(&s, b);
    use(s);
    free(b);
  }
}

// ---------------------------------------------------------------------------
// Status effects: set only on success

ok_if(0) lifetimes(a) int try_find(const char *ref(a) *uninit on_ok out, const char *ref(a) s,
                                   int k) {
  if (k)
    return 1;
  *out = s;
  return 0;
}
ok_if(0) lifetimes(a) int try_bad(const char *ref(a) *uninit on_ok out, const char *ref(a) s,
                                  int k) {
  *out = s;
  if (k)
    return 1; // expect-error: '*out' is set on a return that fails, but the caller takes it to be left alone then
  return 0;
}

void status(int k) {
  char *own a = strdup("a");
  char *own b = strdup("b");
  const char *s = a;
  if (try_find(&s, b, k) == 0) {
    free(a); // s is b's now
    use(s);
    free(b);
  } else {
    free(b); // s is still a's
    use(s);
    free(a);
  }
}

void status_local(int k) {
  char *own a = strdup("a");
  char *own b = strdup("b");
  const char *s = a;
  int rc = try_find(&s, b, k);
  if (rc) {
    free(b);
    use(s);
    free(a);
    return;
  }
  free(a);
  use(s);
  free(b);
}

void status_unknown(int k) {
  char *own a = strdup("a");
  char *own b = strdup("b");
  const char *s = a;
  int rc = try_find(&s, b, k);
  free(a); // expect-error: cannot free 'a' because it is borrowed
  use(s);
  free(b);
  (void)rc;
}

// ---------------------------------------------------------------------------
// Regions: 'region out-parameters belong to the caller's current region

void mk_name(const char *ref(region) *out) { *out = cg_sprintf("n"); }
void region_released(void) {
  size_t m = cg_mark();
  const char *s = NULL;
  mk_name(&s);
  cg_release(m); // expect-error: region released while 's' still points into it
  use(s);
}
void region_ok(void) {
  size_t m = cg_mark();
  const char *s = NULL;
  mk_name(&s);
  use(s);
  cg_release(m);
}
// the caller's own region: fine to pass on
void region_pass(const char *ref(region) *out) { mk_name(out); }
// a region opened here can't fill the caller's pointer
void region_inner(const char *ref(region) *out) {
  size_t m = cg_mark();
  mk_name(out); // expect-error: storing memory from a region opened in this function where the caller can see it
  cg_release(m);
}
void region_local(const char *ref(region) *out) {
  char buf[4] = "x";
  *out = buf; // expect-error: a 'region' borrow is needed here, but this one borrows local variable 'buf', which doesn't live as long as the region
}

// ---------------------------------------------------------------------------
// Struct out-parameters whose fields carry the lifetime

lifetimes(a) void view_set(struct LT(view, a) *v, const char *ref(a) s) { v->p = s; }
lifetimes(a, b) void view_fwd_bad(struct LT(view, a) *v, const char *ref(b) s) {
  view_set(v, s); // expect-error: stored borrow has lifetime 'b' but the field needs 'a'
}
void view_caller(void) {
  char *own b = strdup("x");
  struct view v = {NULL, 0};
  view_set(&v, b);
  free(b); // expect-error: cannot free 'b' because it is borrowed
  use(v.p);
}

// an owned struct handed back through T *own *uninit
lifetimes(a) int mkview(struct LT(view, a) *own *uninit out, const char *ref(a) s) {
  struct view *own v = malloc(sizeof *v);
  if (!v) {
    *out = NULL;
    return -1;
  }
  v->p = s;
  v->n = 0;
  *out = v;
  return 0;
}
lifetimes(a, b) int mkview_bad(struct LT(view, a) *own *uninit out, const char *ref(b) s) {
  struct view *own v = malloc(sizeof *v);
  if (!v) {
    *out = NULL;
    return -1;
  }
  v->p = s;
  v->n = 0;
  *out = v; // expect-error: stored borrow has lifetime 'b' but the field needs 'a'
  return 0;
}
void ownview(void) {
  char *own b = strdup("x");
  struct view *own v = NULL;
  mkview(&v, b);
  free(b); // expect-error: cannot free 'b' because it is borrowed
  if (v)
    use(v->p);
  free(v);
}

// a pointer to a borrowed struct: both the pointer and what the struct holds
lifetimes(a) void view_out(struct LT(view, a) *ref(a) *out, struct LT(view, a) *ref(a) v) {
  *out = v;
}
void viewptr(void) {
  char *own b = strdup("x");
  struct view w = {b, 1};
  struct view *pv = NULL;
  view_out(&pv, &w);
  w.n = 2; // expect-error: cannot assign to 'w.n' because it is borrowed
  use(pv->p);
  free(b);
}

// ---------------------------------------------------------------------------
// Two levels: T *ref(a) *ref(b) *out tracks the middle pointer (b); a is
// what that pointer's pointee holds, which isn't followed further

lifetimes(a, b) void two(const char *ref(a) *ref(b) *out, const char *ref(a) *ref(b) s) {
  *out = s;
}
void two_levels(void) {
  char *own b = strdup("x");
  const char *s = b;
  const char **ps = NULL;
  two(&ps, &s);
  s = "y"; // expect-error: cannot assign to 's' because it is borrowed
  use(*ps);
  free(b);
}

// ---------------------------------------------------------------------------
// libc: strtol's end points into the string (and is always set),
// strtok_r's saveptr and result into str, strsep's into *stringp

void strtol_end(void) {
  char *own b = strdup("12x");
  char *end;
  long v = strtol(b, &end, 10);
  free(b); // expect-error: cannot free 'b' because it is borrowed
  use(end);
  (void)v;
}

void strtol_loop(int n) {
  char *end;
  for (int i = 0; i < n; i++) {
    char *own b = strdup("12x");
    long v = strtol(b, &end, 10);
    use(end);
    free(b); // last turn's end doesn't hold this up: strtol only writes it
    (void)v;
  }
}

void strtok_save(void) {
  char *own b = strdup("a b");
  char *own d = strdup(" ");
  char *save = NULL;
  char *t = strtok_r(b, d, &save);
  free(d); // the delimiters aren't borrowed by the token
  use(t);
  free(b);
}

void strtok_bad(void) {
  char *own b = strdup("a b");
  char *save = NULL;
  strtok_r(b, " ", &save);
  free(b); // expect-error: cannot free 'b' because it is borrowed
  use(strtok_r(NULL, " ", &save));
}

void strsep_tok(void) {
  char *own b = strdup("a b");
  char *s = b;
  char *t = strsep(&s, " ");
  free(b); // expect-error: cannot free 'b' because it is borrowed
  use(t);
}
