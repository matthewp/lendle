// A pointer kept in a struct field or an array element is an alias of
// what it points to, like a local borrow (docs/core.md, "Pointers kept in
// fields and elements"): a field freed or moved through it is freed or
// moved in the original, and the original's own rules apply. What may
// have changed the pointer (a store through another name, a callee, a
// copy) is followed; what can't be named makes it unknown again.
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

// (not a bounds test: its indexing and pointer arithmetic go unchecked)
#pragma lendle no_bounds

void use(const char *s);
struct h {
  char *own s;
  size_t n;
};
struct lifetimes(a) hold {
  struct h *mut(a) h;
};
struct lifetimes(a) tab {
  struct h *mut(a) slot[1];
  int n;
};
struct lifetimes(a) outer {
  struct LT(hold, a) in;
  int k;
};
union lifetimes(a) uh {
  struct h *mut(a) h;
  unsigned long bits;
};
void h_drop(struct h *drop p);
lifetimes(a) void repoint(struct LT(hold, a) *w);
lifetimes(a) void get(struct h *mut(a) *out);
struct LT(hold, static) *mut(static) mystery(void);
struct LT(hold, static) *mut(static) gh;

void holder_double_free(void) {
  struct h v;
  v.s = strdup("a");
  struct hold w = {&v};
  free(w.h->s);
  free(v.s); // expect-error: double free of 'v.s'
}

void holder_ok(void) {
  struct h v;
  v.s = strdup("a");
  struct hold w = {&v};
  free(w.h->s);
}

void read_back(void) {
  struct h v;
  v.s = strdup("a");
  struct hold w;
  w.h = &v;
  struct h *p = w.h;
  free(p->s);
  use(v.s); // expect-error: use of 'v.s' after it was freed
}

void reassigned(void) {
  struct h v, u;
  v.s = strdup("a");
  u.s = strdup("b");
  struct hold w = {&v};
  w.h = &u;
  free(w.h->s);
  free(v.s);
  free(u.s); // expect-error: double free of 'u.s'
}

void dropped(void) {
  struct h v;
  v.s = strdup("a");
  struct hold w = {&v};
  h_drop(w.h);
  use(v.s); // expect-error: use of moved value 'v.s'
}

void copied(void) {
  struct h v;
  v.s = strdup("a");
  struct hold w = {&v};
  struct hold w2 = w;
  free(w2.h->s);
  free(v.s); // expect-error: double free of 'v.s'
}

void nested_copy(void) {
  struct h v;
  v.s = strdup("a");
  struct outer o;
  o.in.h = &v;
  struct outer o2 = o;
  free(o2.in.h->s);
  use(v.s); // expect-error: use of 'v.s' after it was freed
}

void table_in_field(void) {
  struct h v;
  v.s = strdup("a");
  struct tab t = {{&v}, 1};
  struct tab *tp = &t;
  free(tp->slot[0]->s);
  free(v.s); // expect-error: double free of 'v.s'
}

void owned_holder(void) {
  struct h v;
  v.s = strdup("a");
  struct hold *own o = malloc(sizeof *o);
  if (!o) {
    free(v.s);
    return;
  }
  o->h = &v;
  free(o->h->s);
  free(o);
  free(v.s); // expect-error: double free of 'v.s'
}

// written through a pointer to the holder, or to the field
void via_pointer(void) {
  struct h v, u;
  v.s = strdup("a");
  u.s = strdup("b");
  struct hold w = {&v};
  struct hold *pw = &w;
  pw->h = &u;
  free(w.h->s);
  free(u.s); // expect-error: double free of 'u.s'
  free(v.s);
}

void via_slot(void) {
  struct h v, u;
  v.s = strdup("a");
  u.s = strdup("b");
  struct hold w = {&v};
  struct h **pp = &w.h;
  *pp = &u;
  free(w.h->s);
  free(u.s); // expect-error: double free of 'u.s'
  free(v.s);
}

// either of two: the obligation stays on the pointer (as for a local
// borrow that may point to either)
void either(int c) {
  struct h a, b;
  a.s = strdup("a");
  b.s = strdup("b");
  struct hold w;
  if (c)
    w.h = &a;
  else
    w.h = &b;
  free(w.h->s);
  free(a.s); // (one of these is the double free: the obligation says so)
  free(b.s);
} // expect-error: 'w.h->s' is moved out of a borrowed struct and not replaced before 'w' changes or goes out of scope

void either_put_back(int c) {
  struct h a, b;
  a.s = strdup("a");
  b.s = strdup("b");
  struct hold w = {c ? &a : &b};
  free(w.h->s);
  w.h->s = strdup("c");
  free(a.s);
  free(b.s);
}

void table_loop(void) {
  struct h a, b;
  a.s = strdup("a");
  b.s = strdup("b");
  struct h *t[2] = {&a, &b};
  for (int i = 0; i < 2; i++) {
    free(t[i]->s);
    t[i]->s = NULL;
  }
  free(a.s);
  free(b.s);
}

// a drop through an element that may be either: both count as moved
void table_drop(int n) {
  struct h a, b;
  a.s = strdup("a");
  b.s = strdup("b");
  struct h *t[2] = {&a, &b};
  h_drop(t[n & 1]);
  free(a.s); // expect-error: use of moved value 'a.s'
  free(b.s); // expect-error: use of moved value 'b.s'
} // expect-error: 't[]->s' is moved out of a borrowed struct and not replaced

// what may have changed the pointer makes it unknown again: the field
// freed through it must be put back through it, and the original keeps
// its own value
void repointed_by_callee(void) {
  struct h v;
  v.s = strdup("a");
  struct hold w = {&v};
  repoint(&w);
  free(w.h->s);
  w.h->s = NULL;
  free(v.s);
}

void written_by_callee(void) {
  struct h v;
  v.s = strdup("a");
  struct hold w = {&v};
  get(&w.h);
  free(w.h->s);
  w.h->s = NULL;
  free(v.s);
}

void memcpy_into(struct hold *src) {
  struct h v;
  v.s = strdup("a");
  struct hold w = {&v};
  memcpy(&w, src, sizeof w);
  free(w.h->s);
  w.h->s = NULL;
  free(v.s);
}

void memset_holder(void) {
  struct h v;
  v.s = strdup("a");
  struct hold w = {&v};
  memset(&w, 0, sizeof w);
  free(v.s);
}

void store_through_unknown(void) {
  struct h v;
  v.s = strdup("a");
  struct hold w = {&v};
  struct hold *x = mystery();
  x->h = NULL; // may be w.h
  free(w.h->s);
  w.h->s = NULL;
  free(v.s);
}

void store_through_global(void) {
  struct h v;
  v.s = strdup("a");
  struct hold w = {&v};
  gh->h = NULL;
  free(w.h->s);
  w.h->s = NULL;
  free(v.s);
}

void store_through_unknown_unrepaired(void) {
  struct h v;
  v.s = strdup("a");
  struct hold w = {&v};
  struct hold *x = mystery();
  x->h = NULL;
  free(w.h->s);
  free(v.s);
} // expect-error: 'w.h->s' is moved out of a borrowed struct and not replaced

// a union member shares its storage: not followed
void union_member(void) {
  struct h v;
  v.s = strdup("a");
  union LT(uh, _) x;
  x.h = &v;
  x.bits = 0;
  free(v.s);
}

// through a parameter: the obligation is the parameter's
void param_holder(struct h *c) {
  struct hold w = {c};
  free(w.h->s);
} // expect-error: 'c->s' is moved out of a borrowed struct and not replaced before returning

void param_holder_ok(struct h *c) {
  struct hold w = {c};
  free(w.h->s);
  w.h->s = NULL;
}

// a local's address stored through a holder of a parameter
struct lifetimes(a) pr {
  const char *ref(a) name;
};
struct lifetimes(a, b) hp {
  struct LT(pr, a) *mut(b) p;
};
void stash(struct pr *x) {
  char buf[4] = "abc";
  struct hp w = {x};
  w.p->name = buf; // expect-error: storing a reference to local variable 'buf' where the caller can see it
}
