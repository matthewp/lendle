// h76 FIXED (fail closed): an __atomic_* or __c11_atomic_* builtin on an
// object that is a pointer (or a struct) is [untracked-effect]: it has no
// signature lendle can check. What it reaches is unknown afterwards (no
// follow-on errors), and a held pointer's alias entry is gone, so the drop
// through w.h is an untracked take again. Atomics on integers are fine.
//
// h76 HOLE (silent; a missing dimension: compiler builtins that read or
// write through a pointer argument): the `__atomic_*` builtins are not
// calls with parameters as far as lendle can tell, so their pointer
// arguments are neither lent nor written.
//
//   (a) q = __atomic_load_n(&p, ..)     q is not a borrow of p: p is
//       freed, q used.
//   (b) __atomic_store_n(&p, q, ..)     neither a leak of p's old value
//       nor a move of q: both freed later, twice the same block.
//   (c) __atomic_store_n(&w.h, &u, ..)  a held pointer re-pointed behind
//       the alias map (as h74).
// `__atomic_exchange_n` used as a take (`old = xchg(&p, NULL)`) fails
// closed ([untracked-place]), `__sync_*` and `__builtin_memcpy` are
// handled, and C11 `atomic_*` on `_Atomic` objects is refused by type.
// It is these type-generic builtins with no prototype that fall through.
//
// Rust: AtomicPtr<T> holds raw pointers; dereferencing or freeing one is
// `unsafe`. The safe twin is `Option<Box<T>>` behind `&mut`, where (a)
// is E0505 and (b) E0382.
// Matrix: no builtin column. Missing: a row of "calls lendle has no
// declaration for" (type-generic builtins: __atomic_*, __builtin_*_overflow
// result pointers, __builtin_va_copy) on the lend/store primitives; the
// fail-closed answer is [untracked-effect] for a pointer argument of a
// builtin with no known signature.
// Cause: tool/Frontend.cpp lowers a CallExpr through its callee's
// FunctionDecl parameters; clang gives `__atomic_*` its own AST node
// (AtomicExpr, not a CallExpr), which Frontend.cpp has no case for, so
// the sub-expressions are evaluated as plain operands: no lend, no
// store, no value flow.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

struct h {
  char *own s;
};
struct lifetimes(a) hold {
  struct h *mut(a) h;
};
static void h_drop(struct h *drop p) { free(p->s); }

static void load_then_free(void) {
  char *own p = strdup("payload");
  const char *q = __atomic_load_n(&p, __ATOMIC_SEQ_CST); // expect-error: lendle can't follow what this atomic builtin does to the pointer it reaches ('p'
  free(p);
  puts(q); // use after free
}

static void store_owner(void) {
  char *own p = strdup("old");
  char *own q = strdup("new");
  __atomic_store_n(&p, q, __ATOMIC_SEQ_CST); // "old" leaks; q is in both // expect-error: [untracked-effect]
  free(p);
  free(q); // double free
}

static void store_held(void) {
  struct h v, u;
  v.s = strdup("v");
  u.s = strdup("u");
  struct hold w = {&v};
  __atomic_store_n(&w.h, &u, __ATOMIC_SEQ_CST); // expect-error: [untracked-effect]
  h_drop(w.h); // drops u; lendle books it on v
  free(u.s);   // double free; v.s leaks
} // expect-error: 'v.s' leaks // expect-error: 'w.h->s' is moved out of a borrowed struct and not replaced

int main(int argc, char **argv) {
  (void)argv;
  switch (argc) {
  case 1: load_then_free(); break;
  case 2: store_owner(); break;
  default: store_held(); break;
  }
  return 0;
}
