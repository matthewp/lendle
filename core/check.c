// The checker core's entry point: signatures, declaration checks,
// diagnostics, and the loop over function bodies.
#define _POSIX_C_SOURCE 199309L // clock_gettime
#ifdef __APPLE__
#define _DARWIN_C_SOURCE // snprintf: macOS hides it at that POSIX level
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "core.h"

// ---------------------------------------------------------------------------
// --profile

static double prof_t[P_COUNT];
static long prof_n[P_COUNT];

double prof_now(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

void prof_add(int k, double seconds) {
  for (int i = 0; i < P_COUNT; i++) // (a counting loop: the index is checked)
    if (i == k) {
      prof_t[i] += seconds;
      prof_n[i]++;
    }
}

static void prof_print(uint32_t nfns) {
  static const char *ref(static) const names[P_COUNT] = {
      "liveness", "fixpoint", "report pass", "join/copy/compare",
      "transfer", "loans in scope", "decl checks"};
  fprintf(stderr, "lendle profile (%u functions):\n", nfns);
  for (int k = 0; k < P_COUNT; k++)
    if (prof_n[k])
      fprintf(stderr, "  %-20s %8.3fs  %9ld calls\n", names[k], prof_t[k], prof_n[k]);
}

// ---------------------------------------------------------------------------
// Slice types (slices.h): an index out of range is a bug in lendle.

void slice_oob(void) {
  fputs("lendle: internal error: an index out of range\n", stderr);
  abort();
}

// ---------------------------------------------------------------------------
// Diagnostics

bool diag_unchecked(const struct diags *D, lendle_loc loc) {
  return loc != 0 && ir_byte(D->quiet, loc) == 1;
}

// What an unsafe statement allows (d05): following and converting raw
// pointers, what lendle says it can't follow ([untracked-*]), and
// indexing, pointer arithmetic and setting a slice type's fields
// ([bounds], [slice-field]: lendle can't tell the extent). Every
// other diagnostic on the statement (a leak, a use after free, a borrow
// conflict) is still reported; an unsafe block quiets everything.
static bool unsafe_permits(int kind) {
  switch (kind) {
  case LENDLE_D_RawDeref:
  case LENDLE_D_RawConvert:
  case LENDLE_D_RawSlot:
  case LENDLE_D_MayKeep:
  case LENDLE_D_MayKeepVa:
  case LENDLE_D_Untracked:
  case LENDLE_D_UntrackedStore:
  case LENDLE_D_UntrackedEffect:
  case LENDLE_D_UntrackedType:
  case LENDLE_D_UntrackedFnConv:
  case LENDLE_D_VariadicOwner:
  case LENDLE_D_UntrackedAtomic:
  case LENDLE_D_ResultNotStored:
  case LENDLE_D_BoundsIndex:
  case LENDLE_D_BoundsArith:
  case LENDLE_D_BoundsConst:
  case LENDLE_D_BoundsArrayVar:
  case LENDLE_D_BoundsSlicePtr:
  case LENDLE_D_SliceField:
  case LENDLE_D_BoundsLoop:
    return true;
  default:
    return false;
  }
}

// D is the slice type of its hash table (seen, cap): these two are its own.
slice_impl(diags) static void seen_grow(struct diags *D) {
  uint32_t ncap = D->cap ? D->cap * 2 : 256;
  uint64_t *own old = D->seen;
  uint32_t ocap = D->cap;
  D->seen = calloc(ncap, sizeof(uint64_t));
  if (!D->seen) {
    fputs("lendle: out of memory\n", stderr);
    exit(1);
  }
  D->cap = ncap;
  if (old) {
    for (uint32_t i = 0; i < ocap; i++) {
      uint64_t k = old[i];
      if (!k)
        continue;
      uint32_t h = (uint32_t)(k * 0x9E3779B97F4A7C15ull >> 32) & (ncap - 1);
      while (D->seen[h])
        h = (h + 1) & (ncap - 1);
      D->seen[h] = k;
    }
  }
  free(old);
}

static uint64_t str_hash(uint64_t h, const char *s) {
  if (!s)
    return h * 0x100000001B3ull;
  struct chars c = chars_of(s);
  for (uint32_t i = 0; i < c.n; i++)
    h = (h ^ (uint8_t)chars_get(&c, i)) * 0x100000001B3ull;
  return (h ^ 0xFF) * 0x100000001B3ull;
}

// Remember (loc, kind, arguments); false if it was already there. The
// arguments name the variable or place, so two leaks at one '}' are two
// errors.
slice_impl(diags) static bool seen_insert(struct diags *D, lendle_loc loc, int kind,
                                          const char *a0, const char *a1) {
  if ((D->nseen + 1) * 2 > D->cap)
    seen_grow(D);
  uint64_t k =
      str_hash(str_hash(((uint64_t)loc << 8 | (uint64_t)kind) ^ 0xCBF29CE484222325ull, a0), a1);
  if (!k)
    k = 1;
  uint32_t h = (uint32_t)(k * 0x9E3779B97F4A7C15ull >> 32) & (D->cap - 1);
  while (D->seen[h]) {
    if (D->seen[h] == k)
      return false;
    h = (h + 1) & (D->cap - 1);
  }
  D->seen[h] = k;
  D->nseen++;
  return true;
}

bool diag_error(struct diags *D, lendle_loc loc, int kind, int nargs,
                const char *a0, const char *a1) {
  D->last = false;
  if (diag_unchecked(D, loc) || (loc != 0 && ir_byte(D->quiet, loc) == 2 && unsafe_permits(kind)))
    return false;
  if (!seen_insert(D, loc, kind, nargs > 0 ? a0 : NULL, nargs > 1 ? a1 : NULL))
    return false;
  D->emit(D->ctx, kind, loc, nargs, a0, a1);
  D->last = true;
  D->errors++;
  return true;
}

void diag_note(struct diags *D, lendle_loc loc, int kind, int nargs,
               const char *a0, const char *a1) {
  if (!D->last || loc == 0)
    return;
  D->emit(D->ctx, kind, loc, nargs, a0, a1);
}

// ---------------------------------------------------------------------------
// Types and lifetimes

lifetimes(r) struct ann ann_of(const struct LT(tuctx, r) *T, lendle_id type) {
  struct ann a = {0};
  a.lt = LT_NONE;
  a.lt2 = LT_NONE;
  a.rec = -1;
  if (type < 0)
    return a;
  const struct lendle_type *t = ir_type(T->tu->types, type);
  a.is_ptr = t->is_ptr;
  a.is_array = t->is_array;
  a.fn_ptr = t->fn_ptr;
  a.pointee_const = t->pointee_const;
  a.kind = t->kind;
  a.inner_kind = t->inner_kind;
  a.lt = t->lt;
  a.lt2 = t->lt2;
  a.rec = t->rec;
  a.args = t->args;
  a.is_uninit = t->is_uninit;
  a.is_drop = t->is_drop;
  a.is_clear = t->is_clear;
  a.when = t->when;
  a.slot = t->is_ptr && !t->fn_ptr && t->pointee >= 0 &&
           ir_type(T->tu->types, t->pointee)->is_ptr && !ir_type(T->tu->types, t->pointee)->fn_ptr;
  return a;
}

// How a lifetime prints: "_" for elided ones, "?" when elision failed.
lifetimes(r) const char *ref(r) lt_name(const struct LT(tuctx, r) *T, lendle_id lt) {
  if (lt == LT_FAILED)
    return "?";
  // named after a parameter (ref(bk)): its name
  if (lt <= LT_PNAME && lt > LT_PNAME - 0x0fffffff && (uint32_t)(LT_PNAME - lt) < T->tu->strs.n)
    return ir_str(T->tu->strs, LT_PNAME - lt);
  if (lt_ownp(lt) && (uint32_t)(LT_OWNP - lt) < T->tu->strs.n)
    return ir_str(T->tu->strs, LT_OWNP - lt);
  if (lt < 0)
    return "_";
  const char *s = ir_str(T->tu->strs, lt);
  return s[0] == '_' ? "_" : s;
}

static lendle_id find_str(const struct lendle_tu *tu, const char *s) {
  for (uint32_t i = 0; i < tu->strs.n; i++)
    if (strcmp(ir_str(tu->strs, i), s) == 0)
      return (lendle_id)i;
  return -1000; // matches nothing
}

// ---------------------------------------------------------------------------
// Signatures

static bool name_is(const struct lendle_tu *tu, lendle_id name, const char *s) {
  return name >= 0 && strcmp(ir_str(tu->strs, name), s) == 0;
}

static lendle_id elided(uint32_t param, int32_t arg) {
  return LT_ELIDED - (lendle_id)(param * 4096 + (uint32_t)(arg + 1));
}

static bool lt_input(const struct LT(ivec, _) *inputs, lendle_id l) {
  for (uint32_t i = 0; i < inputs->n; i++)
    if (ivec_get(inputs, i) == l)
      return true;
  return false;
}

lifetimes(r) static lendle_id resolve_out(const struct LT(tuctx, r) *T,
                                     const struct LT(ivec, r) *inputs,
                                     bool *failed, lendle_id l) {
  if (l != T->s_under)
    return l;
  if (inputs->n == 1)
    return ivec_get(inputs, 0);
  *failed = true;
  return LT_FAILED;
}

// One parameter's annotations, lowered to the contract's primitives
// (struct effect). `checked`: a checked declaration, whose unannotated
// pointers are borrows that need valid contents (a trusted libc pointer to
// non-const may be an output: memcpy's dest).
static struct effect lower_param(const struct ann *a, lendle_id ilt, bool checked) {
  struct effect e = {{POST_NONE, POST_NONE}, PRE_NONE, {POST_NONE, POST_NONE}, false};
  if (!a->is_ptr || a->fn_ptr)
    return e;
  uint8_t happens = POST_NONE;
  // raw: nothing is lent, moved, required or promised
  if (a->kind == LENDLE_PK_RAW)
    return e;
  if (a->kind == LENDLE_PK_OWN && !a->is_array) {
    // own: the parameter itself moves into the callee, whole
    e.self[0] = e.self[1] = POST_TAKEN;
    e.pre = PRE_VALID;
    if (a->when == LENDLE_WHEN_OK)
      e.self[1] = POST_UNTOUCHED;
    else if (a->when == LENDLE_WHEN_ERR)
      e.self[0] = POST_UNTOUCHED;
    return e;
  }
  e.out = a->inner_kind == LENDLE_PK_OWN || (a->is_uninit && ilt != LT_NONE);
  if (a->is_uninit) {
    e.pre = PRE_EMPTY;
    happens = POST_FILLED;
  } else {
    e.pre = checked || a->pointee_const || a->kind != LENDLE_PK_NONE || e.out ? PRE_VALID
                                                                              : PRE_NONE;
    happens = a->is_drop                                   ? POST_RELEASED
              : a->is_clear                                ? POST_NULLED
              : a->inner_kind == LENDLE_PK_OWN             ? POST_FILLED
              : a->kind == LENDLE_PK_REF || (a->kind == LENDLE_PK_NONE && a->pointee_const)
                  ? POST_NONE
                  : POST_KEEP;
  }
  e.post[0] = e.post[1] = happens;
  if (a->when == LENDLE_WHEN_OK)
    e.post[1] = POST_UNTOUCHED;
  else if (a->when == LENDLE_WHEN_ERR)
    e.post[0] = POST_UNTOUCHED;
  return e;
}

// ---------------------------------------------------------------------------
// Lifetimes named after a parameter or the result (docs/core.md, "Borrows
// tied to a parameter or the result")

// A struct with a mutably borrowed field (mut(a)), by value at any depth.
static bool rec_mut_field(const struct lendle_tu *tu, lendle_id rec) {
  if (rec < 0)
    return false;
  const struct lendle_record *R = ir_record(tu->records, rec);
  for (uint32_t i = 0; i < R->fields.n; i++) {
    lendle_id ft = ir_field(tu->fields, ir_id(R->fields, i))->type;
    if (ft < 0)
      continue;
    const struct lendle_type *t = ir_type(tu->types, ft);
    if (t->is_ptr && t->kind == LENDLE_PK_MUT)
      return true;
    if (!t->is_ptr && t->rec >= 0 && t->rec != rec && rec_mut_field(tu, t->rec))
      return true;
  }
  return false;
}

// The parameter that lifetime name l, written in slot `slot` (a parameter,
// or np for the result), names, or -1.
static int32_t names_param(const struct lendle_sig *b, uint32_t slot, lendle_id l) {
  if (l < 0 || !b->pnames.n)
    return -1;
  struct lendle_list nm = *ir_list(b->pnames, slot);
  for (uint32_t k = 0; k < nm.n && k < b->params.n; k++)
    if (ir_id(nm, k) == l)
      return (int32_t)k;
  return -1;
}

lifetimes(r) static void tie_error(struct LT(sig, r) *s, uint8_t kind, int32_t slot,
                                   int32_t param) {
  if (s->tie_err != TE_NONE)
    return;
  s->tie_err = kind;
  s->tie_slot = slot;
  s->tie_param = param;
}

// An input lifetime (one a result may be elided from): not 'static or
// 'region, not 'return, nor what an owned parameter owns.
lifetimes(r) static bool in_lt(const struct LT(tuctx, r) *T, lendle_id l) {
  return l != T->s_static && l != T->s_region && l != T->s_return && !lt_ownp(l) &&
         l != LT_FAILED && l != LT_NONE;
}

// The name a slot's lifetime gives each parameter it names (the first).
lifetimes(r) static void note_name(const struct lendle_sig *b, struct LT(i32s, r) *refname,
                                   uint32_t slot, lendle_id l) {
  int32_t m = names_param(b, slot, l);
  if (m >= 0 && i32s_get(refname, m) < 0)
    *i32s_at(refname, m) = l;
}
lifetimes(r) static void note_names(const struct LT(tuctx, r) *T, const struct lendle_sig *b,
                                    struct LT(i32s, r) *refname, uint32_t slot, const struct ann *a,
                                    lendle_id ty) {
  const struct lendle_tu *tu = T->tu;
  lendle_id ls[4] = {a->lt, LT_NONE, LT_NONE, LT_NONE};
  lendle_id pt = ty >= 0 && a->is_ptr && !a->fn_ptr ? ir_type(tu->types, ty)->pointee : -1;
  struct lendle_list args = a->args;
  if (pt >= 0) {
    ls[1] = ir_type(tu->types, pt)->lt;
    ls[2] = ir_type(tu->types, pt)->lt2;
    if (!args.n && ir_type(tu->types, pt)->is_ptr)
      args = ir_type(tu->types, pt)->args;
  }
  for (uint32_t k = 0; k < 3; k++)
    note_name(b, refname, slot, ls[k]);
  for (uint32_t k = 0; k < args.n; k++)
    note_name(b, refname, slot, ir_id(args, k));
}

// Parameter k's own lifetime, following ties (ref(bk) on p is bk's): a
// borrow's (named, elided, or named after it when another slot names it),
// what an owned parameter owns (when named), LT_NONE for the rest.
lifetimes(r) static lendle_id param_lt(const struct LT(tuctx, r) *T, const struct lendle_sig *b,
                                       struct LT(sig, r) *s, const struct LT(i32s, r) *refname,
                                       struct LT(u8s, r) *st, struct LT(i32s, r) *pl, uint32_t k) {
  if (u8s_get(st, k) == 2)
    return i32s_get(pl, k);
  if (u8s_get(st, k) == 1) {
    tie_error(s, TE_CYCLE, (int32_t)k, (int32_t)k);
    return LT_FAILED;
  }
  *u8s_at(st, k) = 1;
  struct ann a = anns_get(&s->params, k);
  lendle_id r = LT_NONE;
  if (ann_own(&a) && !a.is_array)
    r = i32s_get(refname, k) >= 0 ? LT_OWNP - i32s_get(refname, k) : LT_NONE;
  else if (a.is_ptr && !a.fn_ptr && a.kind != LENDLE_PK_OWN) {
    lendle_id l = a.lt;
    int32_t m = names_param(b, k, l);
    if (a.lt2 != LT_NONE)
      tie_error(s, TE_INOUT, (int32_t)k, m);
    if (m == (int32_t)k)
      m = -1, l = T->s_under; // ref(p) on p itself: its own lifetime
    if (m >= 0) {
      *i32s_at(&s->tie, k) = m;
      r = param_lt(T, b, s, refname, st, pl, (uint32_t)m);
      struct ann ma = anns_get(&s->params, m);
      if (!ma.is_ptr || ma.fn_ptr || ann_raw(&ma)) {
        tie_error(s, ann_raw(&ma) ? TE_RAW : TE_NOT_PTR, (int32_t)k, m);
        r = LT_FAILED;
      }
    } else if (l == T->s_return) {
      tie_error(s, TE_RETURN_INPUT, (int32_t)k, -1);
      r = LT_FAILED;
    } else if (l == T->s_under || l == LT_NONE)
      r = i32s_get(refname, k) >= 0 ? LT_PNAME - i32s_get(refname, k) : elided(k, -1);
    else
      r = l;
  } else if (i32s_get(refname, k) >= 0 && a.is_ptr && !a.fn_ptr)
    r = LT_PNAME - i32s_get(refname, k); // an array own: named, but owns many
  *u8s_at(st, k) = 2;
  *i32s_at(pl, k) = r;
  return r;
}

// Lifetime l written in slot `slot`, with a parameter's name replaced by
// that parameter's lifetime (*tie: which one). In the result (out), what
// an owned parameter owns can't be named: the function takes it.
lifetimes(r) static lendle_id
    sub_lt(const struct LT(tuctx, r) * T, const struct lendle_sig *b, struct LT(sig, r) * s,
           const struct LT(i32s, r) * pl, uint32_t slot, lendle_id l, bool out, int32_t *tie) {
  int32_t m = names_param(b, slot, l);
  if (m < 0)
    return l;
  if (tie)
    *tie = m;
  struct ann ma = anns_get(&s->params, m);
  if (!ma.is_ptr || ma.fn_ptr || ann_raw(&ma)) {
    tie_error(s, ann_raw(&ma) ? TE_RAW : TE_NOT_PTR, (int32_t)slot, m);
    return LT_FAILED;
  }
  lendle_id r = i32s_get(pl, m);
  if (out && (lt_ownp(r) || (ann_own(&ma) && !ma.is_array))) {
    tie_error(s, TE_OWN_OUT, (int32_t)slot, m);
    return LT_FAILED;
  }
  (void)T;
  return r == LT_NONE ? LT_FAILED : r;
}

// ---------------------------------------------------------------------------
// Calls lendle can't see (docs/core.md): what a callee without a checked
// contract may keep of its pointer arguments.

// Memory of type t (an element, a field, what a pointer points to) may hold
// a data pointer: a pointer, void (anything), a struct lendle can't see
// into, or one with such a field. Function pointers point to code, which
// lives for the whole program.
bool type_holds_ptr(const struct lendle_tu *tu, lendle_id t, uint32_t depth) {
  if (t < 0 || depth > 16)
    return true;
  const struct lendle_type *ty = ir_type(tu->types, t);
  if (ty->fn_ptr)
    return false;
  if (ty->is_ptr || ty->is_void)
    return true;
  if (ty->is_array)
    return type_holds_ptr(tu, ty->pointee, depth + 1);
  if (ty->rec >= 0) {
    const struct lendle_record *R = ir_record(tu->records, ty->rec);
    if (!R->has_def)
      return true;
    for (uint32_t i = 0; i < R->fields.n; i++)
      if (type_holds_ptr(tu, ir_field(tu->fields, ir_id(R->fields, i))->type, depth + 1))
        return true;
  }
  return false;
}

// Type t is a struct lendle can't see into (struct lib; declared, never
// defined) or a typedef name for void (typedef void CURL): the program
// can't make one, only the library can, so a pointer to it is the
// library's own (a handle), whatever it keeps.
bool type_opaque(const struct lendle_tu *tu, lendle_id t) {
  if (t < 0)
    return false;
  const struct lendle_type *ty = ir_type(tu->types, t);
  if (ty->is_void)
    return ty->handle;
  return !ty->is_ptr && !ty->is_array && ty->rec >= 0 &&
         !ir_record(tu->records, ty->rec)->has_def;
}

// Parameter k of the function named n keeps its argument (KEEP_SELF) or
// the pointers in what it points to (KEEP_CONTENTS), if it is one of these
// C library functions: the ones that hold on to a pointer after they
// return. Everything else the C library declares only borrows.
static uint8_t libc_keeps(const struct lendle_tu *tu, lendle_id n, uint32_t k) {
  // a buffer a stream uses until it is closed
  if (name_is(tu, n, "setvbuf") || name_is(tu, n, "setbuf") || name_is(tu, n, "setbuffer"))
    return k == 1 ? KEEP_SELF : KEEP_NONE;
  // a string that becomes part of the environment, the program name for
  // the log, strtok's string between calls, getopt's argv (optarg points
  // into it), a node's key in a tree
  if (name_is(tu, n, "putenv") || name_is(tu, n, "openlog") || name_is(tu, n, "strtok") ||
      name_is(tu, n, "tsearch") || name_is(tu, n, "setstate") || name_is(tu, n, "setstate_r") ||
      name_is(tu, n, "makecontext") || name_is(tu, n, "fopencookie") ||
      name_is(tu, n, "fmemopen") || name_is(tu, n, "aio_read") || name_is(tu, n, "aio_write") ||
      name_is(tu, n, "aio_read64") || name_is(tu, n, "aio_write64") || name_is(tu, n, "hsearch") ||
      name_is(tu, n, "hsearch_r"))
    return k == 0 ? KEEP_SELF : KEEP_NONE;
  if (name_is(tu, n, "getopt") || name_is(tu, n, "getopt_long") ||
      name_is(tu, n, "getopt_long_only") || name_is(tu, n, "initstate") ||
      name_is(tu, n, "initstate_r") || name_is(tu, n, "pthread_setspecific") ||
      name_is(tu, n, "tss_set") || name_is(tu, n, "pthread_attr_setstack") ||
      name_is(tu, n, "pthread_attr_setstackaddr") || name_is(tu, n, "on_exit") ||
      name_is(tu, n, "aio_fsync") || name_is(tu, n, "aio_fsync64"))
    return k == 1 ? KEEP_SELF : KEEP_NONE;
  // a thread's argument
  if (name_is(tu, n, "pthread_create"))
    return k == 3 ? KEEP_SELF : KEEP_NONE;
  if (name_is(tu, n, "thrd_create"))
    return k == 2 ? KEEP_SELF : KEEP_NONE;
  // linked into a queue
  if (name_is(tu, n, "insque"))
    return k <= 1 ? KEEP_SELF : KEEP_NONE;
  // where open_memstream writes the buffer and its size, at each flush
  if (name_is(tu, n, "open_memstream") || name_is(tu, n, "open_wmemstream"))
    return k <= 1 ? KEEP_SELF : KEEP_NONE;
  // the struct is copied, the pointers in it are kept: a sigevent's
  // sival_ptr, an alternate stack, the aiocbs of a list, epoll's data.ptr
  if (name_is(tu, n, "timer_create") || name_is(tu, n, "mq_notify"))
    return k == 1 ? KEEP_CONTENTS : KEEP_NONE;
  if (name_is(tu, n, "sigaltstack") || name_is(tu, n, "sigstack"))
    return k == 0 ? KEEP_CONTENTS : KEEP_NONE;
  if (name_is(tu, n, "lio_listio") || name_is(tu, n, "lio_listio64") ||
      name_is(tu, n, "getaddrinfo_a"))
    return k == 1 || k == 3 ? KEEP_CONTENTS : KEEP_NONE;
  if (name_is(tu, n, "epoll_ctl"))
    return k == 3 ? KEEP_CONTENTS : KEEP_NONE;
  return KEEP_NONE;
}

lifetimes(r) static void build_sig(const struct arena *ref(r) A,
                                   const struct LT(tuctx, r) *T,
                                   const struct lendle_sig *b,
                                   struct LT(sig, r) *s) {
  const struct lendle_tu *tu = T->tu;
  s->name = b->name;
  s->variadic = b->variadic;
  s->system = b->system;
  s->format = b->format;
  s->mark = b->mark;
  s->release = b->release;
  s->region_global = b->region_global;
  s->builtin = B_NONE;
  s->elision_failed = false;
  s->ret_inferred = false;
  s->ret_arg0 = RA_NONE;
  s->ret_fail = RET_OK;
  s->take = -1;
  s->out_i = s->out_src = -1;
  s->null_own = -1;
  s->va_keep = false;
  uint32_t outown = 0; // B_OUTOWN: the out-parameter
  bool out_new = false; // ...out only, set on success
  s->status = false;
  s->ok_rel = b->ok_rel;
  s->ok_k = b->ok_k;
  s->ret = ann_of(T, b->ret);
  s->np = b->params.n;
  s->params = anns_new(A, b->params.n + 1);
  s->plt = i32s_new(A, b->params.n + 1);
  s->ilt = i32s_new(A, b->params.n + 1);
  s->pargs = idlists_new(A, b->params.n + 1);
  for (uint32_t i = 0; i < b->params.n; i++)
    *anns_at(&s->params, i) = ann_of(T, ir_id(b->params, i));

  // libc: functions from system headers. Unannotated, the table below
  // says what they do. A redeclaration with annotations (outside the
  // system headers) is the user's signature and is used as written, with
  // the checked defaults for what it leaves unannotated; only the behaviour
  // annotations can't express is kept, when the user's annotations agree
  // with it (see user_libc below).
  bool user_libc = b->annotated && !b->system && b->system_first;
  if ((!b->annotated && b->system) || user_libc) {
    lendle_id n = b->name;
    // they return their first argument: the same pointer, so the same
    // owner or borrow (f24)
    if (name_is(tu, n, "memcpy") || name_is(tu, n, "memmove"))
      s->ret_arg0 = RA_COPY;
    else if (name_is(tu, n, "memset") || name_is(tu, n, "strcpy") || name_is(tu, n, "strncpy") ||
             name_is(tu, n, "strcat") || name_is(tu, n, "strncat"))
      s->ret_arg0 = RA_SAME;
    // they only look at the allocation's size, not its contents: a shared
    // borrow for the call (buffer code asks with cursors into it live)
    if ((name_is(tu, n, "malloc_usable_size") || name_is(tu, n, "malloc_size")) && s->np > 0)
      anns_at(&s->params, 0)->pointee_const = true;
    if (name_is(tu, n, "malloc") || name_is(tu, n, "aligned_alloc") ||
        name_is(tu, n, "memalign") || name_is(tu, n, "valloc") || name_is(tu, n, "pvalloc"))
      s->builtin = B_ALLOC;
    else if (name_is(tu, n, "calloc"))
      s->builtin = B_ZALLOC;
    else if (name_is(tu, n, "memset"))
      s->builtin = B_MEMSET;
    else if (name_is(tu, n, "memmove"))
      s->builtin = B_MEMMOVE;
    else if (name_is(tu, n, "strdup") || name_is(tu, n, "strndup") || name_is(tu, n, "fopen") ||
             name_is(tu, n, "fdopen") || name_is(tu, n, "tmpfile") ||
             name_is(tu, n, "open_memstream") || name_is(tu, n, "open_wmemstream") ||
             name_is(tu, n, "fopen64") || name_is(tu, n, "tmpfile64") ||
             name_is(tu, n, "fmemopen") || name_is(tu, n, "fopencookie") ||
             name_is(tu, n, "popen") || name_is(tu, n, "opendir") ||
             name_is(tu, n, "fdopendir") || name_is(tu, n, "setmntent") ||
             name_is(tu, n, "wcsdup") || name_is(tu, n, "tempnam") ||
             name_is(tu, n, "canonicalize_file_name") ||
             name_is(tu, n, "get_current_dir_name") || name_is(tu, n, "backtrace_symbols"))
      s->builtin = B_OWNRET;
    else if (name_is(tu, n, "free") || name_is(tu, n, "fclose") || name_is(tu, n, "pclose") ||
             name_is(tu, n, "closedir") || name_is(tu, n, "endmntent") ||
             name_is(tu, n, "free_sized") || name_is(tu, n, "free_aligned_sized") ||
             name_is(tu, n, "freeaddrinfo") || name_is(tu, n, "freeifaddrs"))
      s->builtin = B_FREE;
    else if (name_is(tu, n, "realloc") || name_is(tu, n, "reallocarray"))
      s->builtin = B_REALLOC;
    else if (name_is(tu, n, "getline") || name_is(tu, n, "getdelim") ||
             name_is(tu, n, "asprintf") || name_is(tu, n, "vasprintf") ||
             name_is(tu, n, "posix_memalign"))
      s->builtin = B_OUTOWN;
    // a list they allocate, on success (0), for freeaddrinfo / freeifaddrs
    else if (name_is(tu, n, "getaddrinfo") || name_is(tu, n, "getifaddrs")) {
      s->builtin = B_OUTOWN;
      outown = name_is(tu, n, "getaddrinfo") ? 3 : 0;
      out_new = true;
    }
    // a new string when the buffer given is NULL, else that buffer
    else if (name_is(tu, n, "realpath") || name_is(tu, n, "getcwd")) {
      s->builtin = B_NULLOWN;
      s->null_own = name_is(tu, n, "realpath") ? 1 : 0;
    }
    else if (name_is(tu, n, "scanf") || name_is(tu, n, "fscanf") || name_is(tu, n, "sscanf") ||
             name_is(tu, n, "vscanf") || name_is(tu, n, "vfscanf") || name_is(tu, n, "vsscanf"))
      s->builtin = B_SCANF;
    else if (name_is(tu, n, "strchr") || name_is(tu, n, "strrchr") || name_is(tu, n, "strstr") ||
             name_is(tu, n, "strpbrk") || name_is(tu, n, "memchr") || name_is(tu, n, "memrchr") ||
             name_is(tu, n, "strchrnul") || name_is(tu, n, "rawmemchr") ||
             name_is(tu, n, "strcasestr") || name_is(tu, n, "memmem") ||
             name_is(tu, n, "index") || name_is(tu, n, "rindex"))
      s->builtin = B_SEARCH;
    else if (name_is(tu, n, "strtol") || name_is(tu, n, "strtoul") || name_is(tu, n, "strtoll") ||
             name_is(tu, n, "strtoull") || name_is(tu, n, "strtod") || name_is(tu, n, "strtof") ||
             name_is(tu, n, "strtold") || name_is(tu, n, "strtoimax") ||
             name_is(tu, n, "strtoumax"))
      s->builtin = B_STRTOL;
    else if (name_is(tu, n, "strtok_r") || name_is(tu, n, "strsep"))
      s->builtin = B_STRTOK;
    if (user_libc) {
      // free/fclose still free (rather than move) with an own parameter,
      // malloc's memory is still fresh and calloc's still zeroed with an
      // own result, realloc still keeps what was stored in the block, and
      // getline still fills a T *own * out-parameter. Anything else the
      // table does (strchr's shared result, strtol's endptr, scanf's
      // outputs, memset's zeroing) gives way to the user's signature.
      bool own_ret = ann_own(&s->ret);
      bool own_p0 = s->np > 0 && ann_own(anns_ref(&s->params, 0));
      bool keep = false;
      switch (s->builtin) {
      case B_ALLOC: case B_ZALLOC: case B_OWNRET: keep = own_ret; break;
      case B_FREE: keep = own_p0; break;
      case B_REALLOC: keep = own_ret && own_p0; break;
      case B_OUTOWN:
        keep = outown < s->np && anns_ref(&s->params, outown)->inner_kind == LENDLE_PK_OWN;
        break;
      default: break;
      }
      if (!keep)
        s->builtin = B_NONE;
    }
    if (s->builtin == B_ALLOC || s->builtin == B_ZALLOC || s->builtin == B_OWNRET ||
        s->builtin == B_REALLOC)
      s->ret.kind = LENDLE_PK_OWN;
    if ((s->builtin == B_FREE || s->builtin == B_REALLOC) && s->np > 0) {
      anns_at(&s->params, 0)->kind = LENDLE_PK_OWN;
      s->take = 0;
    }
    // *lineptr (*strp, *memptr) is an owned pointer the callee may free,
    // replace or allocate: as if declared char *own *lineptr. *res of
    // getaddrinfo is out only, set on success: struct addrinfo *own
    // *uninit on_ok res, with ok_if(0); getifaddrs returns 0 or -1
    if (s->builtin == B_OUTOWN && outown < s->np) {
      anns_at(&s->params, outown)->inner_kind = LENDLE_PK_OWN;
      if (out_new) {
        anns_at(&s->params, outown)->is_uninit = true;
        anns_at(&s->params, outown)->when = LENDLE_WHEN_OK;
        s->ok_rel = outown == 0 ? (uint8_t)REL_ZERO_OR_M1 : LENDLE_REL_EQ;
        s->ok_k = 0;
      }
    }
    if (s->builtin == B_NULLOWN && (uint32_t)s->null_own >= s->np)
      s->builtin = B_NONE;
    // the T ** they write, and the string it then points into: strtol's
    // *endptr (always set) into nptr, strtok_r's *saveptr into str,
    // strsep's *stringp into its own old value
    if (s->builtin == B_STRTOL && s->np >= 2) {
      s->out_i = 1;
      s->out_src = 0;
    } else if (s->builtin == B_STRTOK && name_is(tu, n, "strtok_r") && s->np >= 3) {
      s->out_i = 2;
      s->out_src = 0;
    } else if (s->builtin == B_STRTOK && s->np >= 1) {
      s->out_i = 0;
    } else if (s->builtin == B_STRTOL || s->builtin == B_STRTOK)
      s->builtin = B_NONE;
  }

  // Allocator wrappers (alloc_like, ...): the libc behaviour of their
  // kind. The pointer they take is the first owned parameter, else the
  // first pointer parameter; any other parameter is only lent for the call
  // (curl_dbg_malloc(n, __LINE__, __FILE__)), and an own result borrows
  // nothing.
  if (b->alloc != LENDLE_ALLOC_NONE) {
    s->builtin = b->alloc == LENDLE_ALLOC_ALLOC     ? B_ALLOC
                 : b->alloc == LENDLE_ALLOC_ZALLOC  ? B_ZALLOC
                 : b->alloc == LENDLE_ALLOC_REALLOC ? B_REALLOC
                 : b->alloc == LENDLE_ALLOC_DEALLOC ? B_FREE
                                                    : B_NONE;
    if (s->builtin == B_FREE || s->builtin == B_REALLOC) {
      for (uint32_t i = 0; i < s->np && s->take < 0; i++)
        if (ann_own(anns_at(&s->params, i)))
          s->take = (int32_t)i;
      for (uint32_t i = 0; i < s->np && s->take < 0; i++)
        if (anns_ref(&s->params, i)->is_ptr && !anns_ref(&s->params, i)->fn_ptr)
          s->take = (int32_t)i;
      if (s->take >= 0)
        anns_at(&s->params, s->take)->kind = LENDLE_PK_OWN;
      else
        s->builtin = B_NONE; // (an error at the declaration)
    }
    if (s->builtin != B_FREE && s->builtin != B_NONE && s->ret.is_ptr)
      s->ret.kind = LENDLE_PK_OWN;
  }
  // realloc fails without taking its pointer: the old block is still the
  // caller's when the result is NULL (Rust's realloc returns Err and
  // leaves the allocation alone)
  if (s->builtin == B_REALLOC && s->take >= 0)
    anns_at(&s->params, s->take)->when = LENDLE_WHEN_OK;

  // What a callee lendle can't check may keep (docs/core.md, "Calls
  // lendle can't see"). A declaration lendle trusts without seeing the
  // code (a system header's, or an unsafe file's) and that says nothing
  // about its pointers may keep each of them, unless it points to const
  // data that can't hold a pointer (or to const void: bytes); C library
  // functions keep only what
  // the table above says. A `...` keeps what is passed in it, unless the
  // function only reads it (a format attribute, the C library), even when
  // the user redeclares it with annotations. #pragma lendle borrows says
  // a header's functions only borrow. A handle (a pointer to a struct the
  // program can't see into) is the library's own memory: not kept.
  s->keep = u8s_znew(A, b->params.n + 1);
  bool trusted_decl = (b->system || b->unsafe_file) && !b->annotated && !b->lends;
  bool libc = b->libc && (b->system || b->system_first) && !b->unsafe_file;
  for (uint32_t i = 0; i < s->np && trusted_decl; i++) {
    const struct ann *a = anns_ref(&s->params, i);
    // a struct by value: the pointers in it may be kept
    if (!a->is_ptr && !libc && a->rec >= 0 && type_holds_ptr(tu, ir_id(b->params, i), 0))
      *u8s_at(&s->keep, i) = KEEP_CONTENTS;
    if (!a->is_ptr || a->fn_ptr || a->kind != LENDLE_PK_NONE)
      continue;
    lendle_id pt = ir_type(tu->types, ir_id(b->params, i))->pointee;
    // (const void *: bytes, as write's buffer; the callee has no type to
    // find a pointer in them by)
    bool bytes = pt >= 0 && ir_type(tu->types, pt)->is_void;
    if (libc)
      *u8s_at(&s->keep, i) = libc_keeps(tu, b->name, i);
    else if (!type_opaque(tu, pt) && (!a->pointee_const || (!bytes && type_holds_ptr(tu, pt, 0))))
      *u8s_at(&s->keep, i) = KEEP_SELF;
  }
  // A C library function that returns 0 on success keeps nothing when it
  // fails (pthread_create, setvbuf, putenv): an owner moves in only on
  // success, so the caller may free it when the call fails.
  static const char *const keeps_on_ok[] = {
      "pthread_create", "thrd_create", "pthread_setspecific", "tss_set",
      "pthread_attr_setstack", "pthread_attr_setstackaddr", "putenv", "setvbuf",
      "on_exit", "aio_read", "aio_write", "aio_read64", "aio_write64", "aio_fsync",
      "aio_fsync64"};
  if (trusted_decl && libc && !s->ret.is_ptr && s->ok_rel == LENDLE_REL_NONE)
    for (size_t k = 0; k < sizeof keeps_on_ok / sizeof keeps_on_ok[0]; k++)
      if (name_is(tu, b->name, keeps_on_ok[k])) {
        for (uint32_t i = 0; i < s->np; i++)
          if (u8s_get(&s->keep, i) == KEEP_SELF)
            anns_at(&s->params, i)->when = LENDLE_WHEN_OK;
        s->ok_rel = LENDLE_REL_EQ;
        s->ok_k = 0;
      }
  // (hsearch's ENTRY, a struct by value: the pointers in it)
  for (uint32_t i = 0; i < s->np && trusted_decl && libc; i++)
    if (!anns_ref(&s->params, i)->is_ptr && libc_keeps(tu, b->name, i) != KEEP_NONE)
      *u8s_at(&s->keep, i) = KEEP_CONTENTS;
  s->va_keep = b->variadic && b->format == LENDLE_FMT_NONE && !libc && !b->lends &&
               (trusted_decl || (b->annotated && b->system_first));

  // Defaults for checked code: an unannotated pointer parameter is a
  // borrow with a fresh lifetime, shared if it points to const and mutable
  // otherwise; an unannotated pointer result is a borrow of the one input,
  // as in Rust's elision. Trusted declarations (system headers, unsafe
  // files) keep unannotated pointers as they are, and so does main.
  if (!b->system && !b->unsafe_file && !b->is_main) {
    for (uint32_t i = 0; i < s->np; i++) {
      struct ann *a = anns_at(&s->params, i);
      if (a->is_ptr && a->kind == LENDLE_PK_NONE && !a->fn_ptr) {
        a->kind = a->pointee_const ? LENDLE_PK_REF : LENDLE_PK_MUT;
        a->lt = T->s_under;
      }
    }
    if (s->ret.is_ptr && s->ret.kind == LENDLE_PK_NONE && !s->ret.fn_ptr) {
      s->ret_inferred = true;
      s->ret.kind = s->ret.pointee_const ? LENDLE_PK_REF : LENDLE_PK_MUT;
      s->ret.lt = T->s_under;
    }
  }

  // Each '_' input lifetime is distinct; an '_' output takes the single
  // input lifetime, if there is exactly one.
  // A parameter pointing to a borrowed pointer (T *ref(a) *out, or an
  // unannotated T ** in checked code) has that pointer's lifetime as an
  // input of its own, as Rust's &mut &'a T does: elided, it is a fresh one,
  // so only what *out held already (or 'static data) may be stored there,
  // and a result can't be elided from it and another input.
  bool checked = !b->system && !b->unsafe_file && !b->is_main;
  // Lifetimes named after a parameter (ref(bk)) or the result
  // (ref(return)): docs/core.md, "Borrows tied to a parameter or the
  // result". First the name each named parameter goes by, then each
  // parameter's own lifetime (following ties: ref(bk) on p is bk's), then
  // every slot's lifetimes with the names replaced.
  uint32_t np = s->np;
  s->tie = i32s_new(A, np + 1);
  s->itie = i32s_new(A, np + 1);
  s->atie = i32s_new(A, np + 1);
  s->retout = bools_znew(A, np + 1);
  s->inout = bools_znew(A, np + 1);
  s->ret_tied = s->ret_tie_mut = false;
  s->tie_err = TE_NONE;
  s->tie_slot = s->tie_param = -1;
  struct LT(i32s, r) refname = i32s_new(A, np + 1);
  struct LT(i32s, r) pl = i32s_new(A, np + 1);
  struct LT(u8s, r) st = u8s_znew(A, np + 1);
  for (uint32_t i = 0; i < np; i++) {
    *i32s_at(&s->tie, i) = *i32s_at(&s->itie, i) = *i32s_at(&s->atie, i) = -1;
    *i32s_at(&refname, i) = -1;
  }
  for (uint32_t i = 0; i <= np; i++) {
    lendle_id ty = i < np ? ir_id(b->params, i) : b->ret;
    struct ann a = i < np ? anns_get(&s->params, i) : s->ret;
    note_names(T, b, &refname, i, &a, ty);
  }
  for (uint32_t i = 0; i < np; i++)
    param_lt(T, b, s, &refname, &st, &pl, i);
  struct LT(ivec, r) inputs = {NULL, 0, 0};
  struct LT(i32ss, r) argv = i32ss_new(A, np + 1);
  for (uint32_t i = 0; i < s->np; i++) {
    struct ann a = anns_get(&s->params, i);
    bool borrow = ann_borrow(&a);
    lendle_id l = borrow ? i32s_get(&pl, i) : LT_NONE;
    *i32s_at(&s->plt, i) = l;
    // (the contract's annotation: a tie's resolved lifetime when it has a
    // name ('static, 'region, a declared one), else elided)
    if (borrow && i32s_get(&s->tie, i) >= 0)
      anns_at(&s->params, i)->lt = l >= 0 ? l : T->s_under;
    if (borrow && in_lt(T, l) && !lt_input(&inputs, l))
      ivec_push(A, &inputs, l);
    *i32s_at(&s->ilt, i) = LT_NONE;
    lendle_id pt = a.is_ptr && !a.fn_ptr ? ir_type(tu->types, ir_id(b->params, i))->pointee : -1;
    if (pt >= 0 && ir_type(tu->types, pt)->is_ptr && !ir_type(tu->types, pt)->fn_ptr) {
      struct ann ia = ann_of(T, pt);
      lendle_id il = ann_borrow(&ia) ? ia.lt
                     : ia.kind == LENDLE_PK_NONE && checked ? T->s_under
                                                            : LT_NONE;
      if (il == T->s_under)
        il = elided(i, 4094);
      int32_t m = -1;
      il = sub_lt(T, b, s, &pl, i, il, false, &m);
      if (m >= 0)
        *i32s_at(&s->itie, i) = m;
      if (ia.lt2 != LT_NONE) {
        // ref(x, return): in tied to x (an owned parameter), out to the
        // (owned) result
        if (ia.lt2 == T->s_return && m >= 0 && ann_own(anns_at(&s->params, m)) &&
            !anns_ref(&s->params, m)->is_array && ann_borrow(&ia)) {
          il = T->s_return;
          *bools_at(&s->inout, i) = true;
        } else
          tie_error(s, TE_INOUT, i, m);
      }
      *i32s_at(&s->ilt, i) = il;
      if (il != LT_NONE && in_lt(T, il) && !lt_input(&inputs, il))
        ivec_push(A, &inputs, il);
    }
    // T **out to a struct with lifetimes (struct LT(view, a) *own *uninit
    // out, struct LT(view, a) *ref(b) *out): the struct's lifetime
    // arguments are the parameter's, as for struct LT(view, a) *v
    if (!a.args.n && pt >= 0 && ir_type(tu->types, pt)->is_ptr && !ir_type(tu->types, pt)->fn_ptr)
      a.args = ir_type(tu->types, pt)->args;
    struct LT(i32s, r) args = i32s_new(A, a.args.n);
    for (uint32_t j = 0; j < a.args.n; j++) {
      lendle_id x = ir_id(a.args, j);
      if (x == T->s_under)
        x = elided(i, (int32_t)j);
      int32_t m = -1;
      x = sub_lt(T, b, s, &pl, i, x, false, &m);
      if (m >= 0 && i32s_get(&s->atie, i) < 0)
        *i32s_at(&s->atie, i) = m;
      // (a struct passed by value can't borrow from a result that doesn't
      // exist yet)
      if (x == T->s_return && !a.is_ptr)
        tie_error(s, TE_RETURN_INPUT, i, -1);
      *i32s_at(&args, j) = x;
      if (in_lt(T, x) && !lt_input(&inputs, x))
        ivec_push(A, &inputs, x);
    }
    *i32ss_at(&argv, i) = args;
  }
  if (s->ret_inferred) {
    if (inputs.n == 1) {
      // A borrow of a shared borrow is shared, whatever the result's type.
      for (uint32_t i = 0; i < s->np; i++)
        if (i32s_get(&s->plt, i) == ivec_get(&inputs, 0) &&
            anns_ref(&s->params, i)->kind == LENDLE_PK_REF)
          s->ret.kind = LENDLE_PK_REF;
    } else {
      // Nothing to elide from: an error, unless the signature is trusted
      // (unsafe). Either way callers see a plain pointer that may borrow
      // from any argument, like an unannotated libc function.
      if (!b->unsafe_fn)
        s->ret_fail = inputs.n == 0 ? RET_NO_INPUT : RET_SEVERAL;
      else
        s->ret_inferred = false;
      s->ret.kind = LENDLE_PK_NONE;
      s->ret.lt = LT_NONE;
    }
  }
  bool failed = false;
  // (the result's lifetimes may name a parameter, never an owned one,
  // whose memory the function takes, nor the result itself)
  if (s->ret.lt2 != LT_NONE)
    tie_error(s, TE_INOUT, (int32_t)np, -1);
  lendle_id rl = ann_borrow(&s->ret) ? sub_lt(T, b, s, &pl, np, s->ret.lt, true, NULL) : LT_NONE;
  if (rl == T->s_return) {
    tie_error(s, TE_RETURN_RESULT, (int32_t)np, -1);
    rl = LT_FAILED;
  }
  s->rlt = ann_borrow(&s->ret) ? resolve_out(T, &inputs, &failed, rl) : LT_NONE;
  if (ann_borrow(&s->ret) && rl != s->ret.lt)
    s->ret.lt = s->rlt >= 0 ? s->rlt : T->s_under;
  struct LT(i32s, r) rargs = i32s_new(A, s->ret.args.n);
  for (uint32_t j = 0; j < s->ret.args.n; j++) {
    lendle_id x = sub_lt(T, b, s, &pl, np, ir_id(s->ret.args, j), true, NULL);
    if (x == T->s_return) {
      tie_error(s, TE_RETURN_RESULT, (int32_t)np, -1);
      x = LT_FAILED;
    }
    *i32s_at(&rargs, j) = resolve_out(T, &inputs, &failed, x);
  }
  s->rargs = idlist_of(rargs);
  // T *ref(a) *f(...): the lifetime of the borrow the result points to
  s->rilt = LT_NONE;
  lendle_id rpt =
      b->ret >= 0 && s->ret.is_ptr && !s->ret.fn_ptr ? ir_type(tu->types, b->ret)->pointee : -1;
  if (rpt >= 0 && ir_type(tu->types, rpt)->is_ptr && !ir_type(tu->types, rpt)->fn_ptr) {
    struct ann ia = ann_of(T, rpt);
    bool f2 = false;
    if (ia.lt2 != LT_NONE)
      tie_error(s, TE_INOUT, (int32_t)np, -1);
    if (ann_borrow(&ia)) {
      lendle_id x = sub_lt(T, b, s, &pl, np, ia.lt, true, NULL);
      if (x == T->s_return) {
        tie_error(s, TE_RETURN_RESULT, (int32_t)np, -1);
        x = LT_FAILED;
      }
      s->rilt = resolve_out(T, &inputs, &f2, x);
    }
    if (f2)
      s->rilt = LT_NONE;
  }
  s->elision_failed = failed;
  // 'return in a parameter: what an out-parameter points to (or the
  // struct it fills) borrows from the result. A borrowed result: its
  // lifetime. An owned one: the memory the caller gets back (retout; the
  // caller ties it to where it stores the result). Anything else has no
  // result to borrow from.
  for (uint32_t i = 0; i < np; i++) {
    bool any = i32s_get(&s->ilt, i) == T->s_return;
    for (uint32_t j = 0; j < i32ss_ref(&argv, i)->n; j++)
      any = any || i32s_get(i32ss_ref(&argv, i), j) == T->s_return;
    if (!any)
      continue;
    if (ann_own(&s->ret) && !s->ret.is_array) {
      *bools_at(&s->retout, i) = true;
      s->ret_tied = true;
      // (a mutable borrow of it: a mut(return) cursor, or a struct with
      // a mutable borrowed field)
      lendle_id pt = ir_type(tu->types, ir_id(b->params, i))->pointee;
      struct ann ia = pt >= 0 ? ann_of(T, pt) : anns_get(&s->params, i);
      if ((i32s_get(&s->ilt, i) == T->s_return && ia.kind == LENDLE_PK_MUT) ||
          (i32s_get(&s->ilt, i) != T->s_return && rec_mut_field(tu, anns_ref(&s->params, i)->rec)))
        s->ret_tie_mut = true;
    } else if (ann_borrow(&s->ret) && s->rlt != LT_FAILED && s->rlt != LT_NONE) {
      if (i32s_get(&s->ilt, i) == T->s_return)
        *i32s_at(&s->ilt, i) = s->rlt;
      for (uint32_t j = 0; j < i32ss_ref(&argv, i)->n; j++)
        if (i32s_get(i32ss_ref(&argv, i), j) == T->s_return)
          *i32s_at(i32ss_at(&argv, i), j) = s->rlt;
    } else
      tie_error(s, TE_RETURN_RESULT, (int32_t)i, -1);
  }
  for (uint32_t i = 0; i < np; i++)
    *idlists_at(&s->pargs, i) = idlist_of(i32ss_get(&argv, i));
  // A function pointer type has no parameter names to tie to, and ref(x)
  // there is a lifetime named x; 'return or ref(x, return) can't be
  // followed through it (fail closed: an error at each call)
  if (!b->pnames.n) {
    bool bad = s->ret.lt == T->s_return || s->rilt == T->s_return;
    for (uint32_t i = 0; i < np; i++) {
      lendle_id pt = anns_ref(&s->params, i)->is_ptr && !anns_ref(&s->params, i)->fn_ptr
                         ? ir_type(tu->types, ir_id(b->params, i))->pointee
                         : -1;
      bad = bad || anns_ref(&s->params, i)->lt == T->s_return || bools_get(&s->retout, i) ||
            bools_get(&s->inout, i) || (pt >= 0 && ir_type(tu->types, pt)->lt2 >= 0);
    }
    if (bad) {
      s->tie_err = TE_FNPTR;
      s->ret_tied = false;
      for (uint32_t i = 0; i < np; i++)
        *bools_at(&s->retout, i) = *bools_at(&s->inout, i) = false;
    }
  }

  // Status-correlated effects: what success is. A pointer result succeeds
  // when it isn't NULL, unless ok_if/ok_unless says otherwise; anything
  // else must say (an error at the declaration, and the effects happen
  // always).
  // What an owned result's memory is (callers and the body both use it)
  s->ret_mem = RM_NONE;
  if (ann_own(&s->ret)) {
    if (s->builtin == B_ALLOC)
      s->ret_mem = RM_FRESH;
    else if (s->builtin == B_ZALLOC)
      s->ret_mem = RM_ZEROED;
    else if (s->builtin == B_REALLOC ||
             (b->ret >= 0 && ir_type(tu->types, b->ret)->pointee >= 0 &&
              ir_type(tu->types, ir_type(tu->types, b->ret)->pointee)->is_void))
      s->ret_mem = RM_UNLESS_GIVEN;
  }

  for (uint32_t i = 0; i < s->np; i++)
    if (anns_ref(&s->params, i)->when != LENDLE_WHEN_ALWAYS)
      s->status = true;
  s->eff = effects_new(A, s->np + 1);
  if (s->status && s->ok_rel == LENDLE_REL_NONE) {
    if (s->ret.is_ptr) {
      s->ok_rel = LENDLE_REL_NE;
      s->ok_k = 0;
    } else {
      s->status = false;
      for (uint32_t i = 0; i < s->np; i++)
        anns_at(&s->params, i)->when = LENDLE_WHEN_ALWAYS;
    }
  }
  for (uint32_t i = 0; i < s->np; i++)
    *effects_at(&s->eff, i) = lower_param(anns_at(&s->params, i), i32s_get(&s->ilt, i), checked);
}

// ---------------------------------------------------------------------------
// Declaration checks

static bool lt_declared(struct lendle_list declared, lendle_id lt) {
  for (uint32_t i = 0; i < declared.n; i++)
    if (ir_id(declared, i) == lt)
      return true;
  return false;
}

// A lifetime name that names a parameter of declaration FD, or the
// result (ref(bk), ref(return)): resolved by build_sig, not declared.
lifetimes(r) static bool lt_named(const struct LT(tuctx, r) *T, const struct lendle_decl *fd,
                                  lendle_id lt) {
  if (!fd)
    return false;
  if (lt == T->s_return)
    return true;
  for (uint32_t k = 0; k < fd->params.n; k++)
    if (ir_param(fd->params, k)->name == lt && !lt_declared(fd->lts, lt))
      return true;
  return false;
}

lifetimes(r) static void check_lt(const struct LT(tuctx, r) *T, struct diags *D,
                                  struct lendle_list declared, lendle_id lt, lendle_loc loc,
                                  const struct lendle_decl *fd) {
  if (lt == LT_NONE || lt == T->s_under || lt == T->s_static || lt == T->s_region)
    return;
  if (!lt_declared(declared, lt) && !lt_named(T, fd, lt))
    diag_error(D, loc, LENDLE_D_UndeclaredLt, 1, ir_str(T->tu->strs, lt), NULL);
}

lifetimes(r) static void check_lts(const struct LT(tuctx, r) *T, struct diags *D,
                                   struct lendle_list declared, const struct ann *a,
                                   lendle_loc loc, const struct lendle_decl *fd) {
  check_lt(T, D, declared, a->lt, loc, fd);
  check_lt(T, D, declared, a->lt2, loc, fd);
  for (uint32_t i = 0; i < a->args.n; i++)
    check_lt(T, D, declared, ir_id(a->args, i), loc, fd);
}

// What a tie the contract can't have says (enum tie_err).
lifetimes(r) static void tie_message(const struct LT(tuctx, r) *T, const struct lendle_decl *d,
                                     const struct LT(sig, r) *s, char *buf, size_t n) {
  const struct lendle_tu *tu = T->tu;
  const char *slot = s->tie_slot >= 0 && (uint32_t)s->tie_slot < d->params.n
                         ? ir_str(tu->strs, ir_param(d->params, s->tie_slot)->name)
                         : "the result";
  const char *named = s->tie_param >= 0 && (uint32_t)s->tie_param < d->params.n
                          ? ir_str(tu->strs, ir_param(d->params, s->tie_param)->name)
                          : "?";
  switch (s->tie_err) {
  case TE_NOT_PTR:
    snprintf(buf, n, "'%s' borrows from parameter '%s', which isn't a pointer", slot, named);
    break;
  case TE_RAW:
    snprintf(buf, n, "'%s' borrows from parameter '%s', which is a raw pointer: it lends "
                     "nothing to borrow from (take a borrow, or make it raw too)", slot, named);
    break;
  case TE_OWN_OUT:
    snprintf(buf, n, "the result can't borrow from '%s': the function takes it (own), so nothing "
                     "borrowed from it outlives the call (tie an out-parameter to the result "
                     "instead: ref(return))", named);
    break;
  case TE_CYCLE:
    snprintf(buf, n, "'%s' borrows from itself through other parameters", slot);
    break;
  case TE_RETURN_INPUT:
    snprintf(buf, n, "'%s' comes in before there is a result to borrow from: only what an "
                     "out-parameter points to can borrow from the result (T *ref(return) *out, "
                     "struct LT(s, return) *out)", slot);
    break;
  case TE_RETURN_RESULT:
    snprintf(buf, n,
             "%s%s%s can't borrow from the result: ref(return) needs a pointer result and "
             "goes on what an out-parameter points to",
             s->tie_slot >= 0 && (uint32_t)s->tie_slot < s->np ? "'" : "", slot,
             s->tie_slot >= 0 && (uint32_t)s->tie_slot < s->np ? "'" : "");
    break;
  default:
    snprintf(buf, n, "ref(x, return) on '%s': it goes on what an out-parameter points to "
                     "(T *ref(x, return) *p), with x an owned parameter and an owned result", slot);
    break;
  }
}

static bool needs_ann(const struct ann *a) {
  return a->is_ptr && a->kind == LENDLE_PK_NONE && !a->fn_ptr;
}

// Two types' annotations (as written, before defaults) differ.
lifetimes(r) static bool ann_differs(const struct LT(tuctx, r) *T, lendle_id x, lendle_id y) {
  struct ann a = ann_of(T, x), b = ann_of(T, y);
  if (a.is_ptr != b.is_ptr || a.fn_ptr)
    return false;
  if (a.kind != b.kind || a.inner_kind != b.inner_kind || a.is_uninit != b.is_uninit ||
      a.is_drop != b.is_drop || a.is_clear != b.is_clear || a.when != b.when)
    return true;
  // T *ref(a) *out: the lifetime of the pointer it points to
  lendle_id px = x >= 0 ? ir_type(T->tu->types, x)->pointee : -1,
            py = y >= 0 ? ir_type(T->tu->types, y)->pointee : -1;
  if (a.is_ptr && px >= 0 && py >= 0) {
    struct ann ia = ann_of(T, px), ib = ann_of(T, py);
    if (ann_borrow(&ia) && ann_borrow(&ib) && ia.lt != ib.lt)
      return true;
  }
  return ann_borrow(&a) && a.lt != b.lt;
}

// Lifetime arguments other than '_' (a struct with lifetime parameters
// named plainly gets '_' for each: elision, not an annotation).
lifetimes(r) static bool args_written(const struct LT(tuctx, r) *T, const struct ann *a) {
  for (uint32_t i = 0; i < a->args.n; i++)
    if (ir_id(a->args, i) != T->s_under)
      return true;
  return false;
}

// A type has an annotation written on it (or on the pointer it points to).
lifetimes(r) static bool ann_written(const struct LT(tuctx, r) *T, lendle_id x) {
  if (x < 0)
    return false;
  struct ann a = ann_of(T, x);
  if (a.kind != LENDLE_PK_NONE || a.inner_kind != LENDLE_PK_NONE || args_written(T, &a) ||
      a.is_uninit || a.is_drop || a.is_clear || a.when)
    return true;
  lendle_id px = ir_type(T->tu->types, x)->pointee;
  if (a.is_ptr && px >= 0) {
    struct ann ia = ann_of(T, px);
    return ia.kind != LENDLE_PK_NONE || args_written(T, &ia);
  }
  return false;
}

// Declaration d (in a header, say) and the function's contract disagree on
// an annotation. With `whole`, every slot counts (code that sees only d is
// checked against what it says, annotated or not); otherwise only the
// slots d annotates (the others inherit the contract's).
lifetimes(r) static bool redecl_differs(const struct LT(tuctx, r) *T, const struct lendle_decl *d,
                                        bool whole) {
  const struct lendle_sig *b = ir_sig(T->tu->sigs, d->sig);
  if (b->params.n != d->params.n)
    return false;
  if ((whole || ann_written(T, d->type)) && ann_differs(T, d->type, b->ret))
    return true;
  for (uint32_t i = 0; i < d->params.n; i++)
    if ((whole || ann_written(T, ir_param(d->params, i)->type)) &&
        ann_differs(T, ir_param(d->params, i)->type, ir_id(b->params, i)))
      return true;
  return false;
}

lifetimes(r) static void check_decl(const struct LT(tuctx, r) *T, struct diags *D,
                                    const struct lendle_decl *d) {
  const struct lendle_tu *tu = T->tu;
  if (d->kind == LENDLE_DECL_FUNC) {
    // Unannotated parameters and results take the defaults (build_sig).
    for (uint32_t i = 0; i < d->params.n; i++) {
      const struct lendle_param *p = ir_param(d->params, i);
      struct ann a = ann_of(T, p->type);
      check_lts(T, D, d->lts, &a, p->loc, d);
      // T *ref(a) *out: the pointer it points to
      lendle_id pt = p->type >= 0 ? ir_type(tu->types, p->type)->pointee : -1;
      if (a.is_ptr && pt >= 0 && ir_type(tu->types, pt)->is_ptr) {
        struct ann ia = ann_of(T, pt);
        check_lts(T, D, d->lts, &ia, p->loc, d);
      }
    }
    struct ann r = ann_of(T, d->type);
    check_lts(T, D, d->lts, &r, d->loc, d);
    const struct LT(sig, r) *s = sigs_ref(&T->sigs, d->sig);
    if (s->tie_err != TE_NONE) {
      char buf[400];
      tie_message(T, d, s, buf, sizeof buf);
      lendle_loc at = s->tie_slot >= 0 && (uint32_t)s->tie_slot < d->params.n
                          ? ir_param(d->params, s->tie_slot)->loc
                          : d->loc;
      diag_error(D, at, LENDLE_D_TieBad, 2, ir_str(tu->strs, d->name), buf);
    }
    // (lifetimes(return) would hide what ref(return) means)
    if (lt_declared(d->lts, T->s_return))
      diag_error(D, d->loc, LENDLE_D_TieBad, 2, ir_str(tu->strs, d->name),
                 "'return' names the result's lifetime (ref(return)), not one to declare");
    if (d->sig_loc && redecl_differs(T, d, true)) {
      if (diag_error(D, d->loc, LENDLE_D_RedeclMismatch, 1, ir_str(tu->strs, d->name), NULL))
        diag_note(
            D, d->sig_loc, LENDLE_N_Info, 1,
            "the definition, whose annotations calls in this file are checked against, is here",
            NULL);
    } else if (d->attr_mismatch || redecl_differs(T, d, false))
      diag_error(D, d->loc, LENDLE_D_RedeclMismatch, 1, ir_str(tu->strs, d->name), NULL);
    if (d->bad_ann_arg)
      diag_error(D, d->loc, LENDLE_D_AnnArg, 2, d->bad_ann_arg == 1 ? "ok_if" : "ok_unless",
                 ir_str(tu->strs, d->name));
    if (d->slice_impl_err) {
      char buf[300];
      const char *nm = d->slice_impl_bad >= 0 ? ir_str(tu->strs, d->slice_impl_bad) : "";
      if (!nm[0])
        snprintf(buf, sizeof buf, "slice_impl() needs the slice type it implements");
      else if (d->slice_impl_err == 1)
        snprintf(buf, sizeof buf,
                 "slice_impl(%s) names no struct: write a struct tag or typedef declared "
                 "before it", nm);
      else
        snprintf(buf, sizeof buf, "slice_impl(%s): '%s' isn't a slice type; give it "
                 "slice(ptr, len)", nm, nm);
      diag_error(D, d->loc, LENDLE_D_TieBad, 2, ir_str(tu->strs, d->name), buf);
    }
    // on_ok / on_err need an effect to make conditional, and a result
    // that says what success is
    bool any_when = false, any_ptr = false;
    for (uint32_t i = 0; i < d->params.n; i++) {
      struct ann a = ann_of(T, ir_param(d->params, i)->type);
      if (ir_param(d->params, i)->type >= 0 &&
          ir_type(tu->types, ir_param(d->params, i)->type)->raw_mixed)
        diag_error(D, ir_param(d->params, i)->loc, LENDLE_D_RawMixed, 2,
                   ir_str(tu->strs, ir_param(d->params, i)->name), "another annotation");
      if (a.is_ptr && !a.fn_ptr)
        any_ptr = true;
      if (a.when == LENDLE_WHEN_ALWAYS)
        continue;
      any_when = true;
      if (!(a.is_ptr && (a.kind == LENDLE_PK_OWN || a.is_uninit || a.is_drop || a.is_clear)))
        diag_error(D, ir_param(d->params, i)->loc, LENDLE_D_StatusNoEffect, 2,
                   ir_str(tu->strs, ir_param(d->params, i)->name), ir_str(tu->strs, d->name));
    }
    const struct lendle_sig *bs = ir_sig(tu->sigs, d->sig);
    if (any_when && bs->ok_rel == LENDLE_REL_NONE && !ann_of(T, d->type).is_ptr)
      diag_error(D, d->loc, LENDLE_D_StatusNoPred, 1, ir_str(tu->strs, d->name), NULL);
    if ((bs->alloc == LENDLE_ALLOC_REALLOC || bs->alloc == LENDLE_ALLOC_DEALLOC) && !any_ptr)
      diag_error(D, d->loc, LENDLE_D_AllocNoParam, 2, ir_str(tu->strs, d->name),
                 bs->alloc == LENDLE_ALLOC_REALLOC ? "realloc_like" : "dealloc_like");
    if (s->elision_failed)
      diag_error(D, d->loc, LENDLE_D_ElideFail, 1, ir_str(tu->strs, d->name), NULL);
    if (s->ret_fail == RET_NO_INPUT)
      diag_error(D, d->loc, LENDLE_D_ElideNoInput, 1, ir_str(tu->strs, d->name), NULL);
    else if (s->ret_fail == RET_SEVERAL &&
             diag_error(D, d->loc, LENDLE_D_ElideSeveral, 1, ir_str(tu->strs, d->name), NULL)) {
      // T **pp: the pointer *pp has a lifetime of its own (Rust: &mut &T
      // has two)
      for (uint32_t i = 0; i < s->np; i++)
        if (i32s_get(&s->ilt, i) != LT_NONE && i32s_get(&s->ilt, i) < LT_ELIDED &&
            i < d->params.n) {
          diag_note(D, ir_param(d->params, i)->loc, LENDLE_N_Info, 1,
                    "the pointer this parameter points to has a lifetime of its own, "
                    "as in Rust's &mut &T: name the one the result borrows with lifetimes(a)",
                    NULL);
          break;
        }
    }
  } else if (d->kind == LENDLE_DECL_RECORD) {
    const struct lendle_record *rec = ir_record(tu->records, d->rec);
    if (rec->slice_err != LENDLE_SLICE_OK) {
      char buf[300];
      switch (rec->slice_err) {
      case LENDLE_SLICE_NOFIELD:
        snprintf(buf, sizeof buf, "slice(...) names '%s', which isn't a field of the struct",
                 rec->slice_bad >= 0 ? ir_str(tu->strs, rec->slice_bad) : "?");
        break;
      case LENDLE_SLICE_NOTPTR:
        snprintf(buf, sizeof buf, "the first field slice(...) names must be the pointer to "
                 "the elements, or an array of them");
        break;
      case LENDLE_SLICE_NOTINT:
        snprintf(buf, sizeof buf, "the second field slice(...) names must be an integer, "
                 "the number of elements");
        break;
      default:
        snprintf(buf, sizeof buf, "slice(...) takes two field names, the pointer and then "
                 "the length: slice(ptr, len)");
        break;
      }
      diag_error(D, d->loc, LENDLE_D_TieBad, 2,
                 ir_str(tu->strs, rec->name)[0] ? ir_str(tu->strs, rec->name) : "struct", buf);
    }
    for (uint32_t i = 0; i < rec->fields.n; i++) {
      const struct lendle_field *f = ir_field(tu->fields, ir_id(rec->fields, i));
      struct ann a = ann_of(T, f->type);
      if (f->type >= 0 && ir_type(tu->types, f->type)->unknown)
        diag_error(D, f->loc, LENDLE_D_UntrackedType, 2, ir_str(tu->strs, f->name),
                   "a spelling it doesn't know");
      if (f->type >= 0 && ir_type(tu->types, f->type)->raw_mixed)
        diag_error(D, f->loc, LENDLE_D_RawMixed, 2, ir_str(tu->strs, f->name),
                   "another annotation");
      if (needs_ann(&a))
        diag_error(D, f->loc, LENDLE_D_NeedAnn, 1, ir_str(tu->strs, f->name), NULL);
      if (ann_borrow(&a) && a.lt == T->s_under)
        diag_error(D, f->loc, LENDLE_D_UndeclaredLt, 1, "_", NULL);
      for (uint32_t j = 0; j < a.args.n; j++)
        if (ir_id(a.args, j) == T->s_under) {
          diag_error(D, f->loc, LENDLE_D_FieldLtArgs, 2, ir_str(tu->strs, f->name),
                     ir_str(tu->strs, ir_record(tu->records, a.rec)->name));
          break;
        }
      check_lts(T, D, rec->lts, &a, f->loc, NULL);
      if (a.lt2 != LT_NONE)
        diag_error(D, f->loc, LENDLE_D_TieBad, 2, ir_str(tu->strs, rec->name),
                   "a field has one lifetime: ref(x, return) goes on what an out-parameter "
                   "points to");
    }
  }
  // Globals aren't tracked, so they need no annotations.
}

// How deep the owned fields of record REC are nested in structs held by
// value (1: a field of its own; 0: none), saturating past NEST_MAX + 2.
// The walks over a struct's owned fields stop at NEST_MAX (the core's
// FIELD_DEPTH): deeper ones would be skipped silently, so such a record
// is an error (fail closed, k09). MEMO holds depth + 1 per record.
enum { NEST_MAX = 64 };
static uint32_t own_depth(const struct lendle_tu *tu, lendle_id rec, struct u16s *memo,
                          uint32_t guard) {
  if (rec < 0 || guard > NEST_MAX + 2)
    return 0;
  if (u16s_get(memo, rec))
    return u16s_get(memo, rec) - 1u;
  const struct lendle_record *R = ir_record(tu->records, rec);
  uint32_t d = 0;
  if (R->has_def && !R->is_union)
    for (uint32_t i = 0; i < R->fields.n; i++) {
      lendle_id ft = ir_field(tu->fields, ir_id(R->fields, i))->type;
      if (ft < 0)
        continue;
      const struct lendle_type *t = ir_type(tu->types, ft);
      bool one = t->is_array && t->count == 1;
      if (t->is_array && !one)
        continue;
      if (t->is_ptr && t->kind == LENDLE_PK_OWN) {
        if (d < 1)
          d = 1;
      } else if (!t->is_ptr && t->rec >= 0) {
        uint32_t sub = own_depth(tu, t->rec, memo, guard + 1);
        if (sub && sub + 1 > d)
          d = sub + 1 > NEST_MAX + 2 ? NEST_MAX + 2 : sub + 1;
      }
    }
  *u16s_at(memo, rec) = (uint16_t)(d + 1);
  return d;
}

// A function converted to a function pointer type: its parameters and
// result must be owned, shared or mutable as the type says (as fn types
// must match in Rust), or calls through the pointer would be checked
// against the wrong signature: `void (*f)(T *) = sb_free;` then f(b) frees
// what the caller still holds. Unannotated pointers on a trusted side
// (system headers) aren't compared.
lifetimes(r) static const char *ref(r) kind_word(uint8_t k) {
  return k == LENDLE_PK_OWN   ? "'own'"
         : k == LENDLE_PK_MUT ? "a mutable borrow"
         : k == LENDLE_PK_RAW ? "a raw pointer"
                              : "a shared borrow";
}

lifetimes(r) static void check_fnconv(const struct arena *ref(r) A,
                                      const struct LT(tuctx, r) *T, struct diags *D,
                                      lendle_loc loc, lendle_id src, lendle_id dst) {
  const struct LT(sig, r) *f = sigs_ref(&T->sigs, src);
  const struct LT(sig, r) *t = sigs_ref(&T->sigs, dst);
  const struct lendle_sig *fs = ir_sig(T->tu->sigs, src), *ts = ir_sig(T->tu->sigs, dst);
  bool trusted = fs->system || fs->unsafe_file || ts->system || ts->unsafe_file;
  char *mut(r) msg = arena_alloc(A, 200);
  msg[0] = 0;
  for (uint32_t i = 0; i < f->np && i < t->np && !msg[0]; i++) {
    struct ann a = anns_get(&f->params, i), b = anns_get(&t->params, i);
    if (!a.is_ptr || !b.is_ptr || a.fn_ptr || b.fn_ptr || a.kind == LENDLE_PK_NONE ||
        b.kind == LENDLE_PK_NONE)
      continue;
    // a raw pointer is the weakest promise: a function taking one may be
    // called with a borrow (it keeps no loan, and can't use it without
    // unsafe), but not the other way round (it would use what the caller
    // can't vouch for), and not for an owner (nobody would take it)
    if (a.kind == LENDLE_PK_RAW || b.kind == LENDLE_PK_RAW) {
      if (a.kind != b.kind && (a.kind != LENDLE_PK_RAW || b.kind == LENDLE_PK_OWN))
        snprintf(msg, 200, "parameter %u is %s in the function but %s in the pointer type", i + 1,
                 kind_word(a.kind), kind_word(b.kind));
      continue;
    }
    // a mutable borrow where the type lends shared lets it write what the
    // caller only shares; the other way round is harmless
    if ((a.kind == LENDLE_PK_OWN) != (b.kind == LENDLE_PK_OWN) ||
        (a.kind == LENDLE_PK_MUT && b.kind == LENDLE_PK_REF))
      snprintf(msg, 200, "parameter %u is %s in the function but %s in the pointer type", i + 1,
               kind_word(a.kind), kind_word(b.kind));
    else if ((a.inner_kind == LENDLE_PK_OWN) != (b.inner_kind == LENDLE_PK_OWN) && !trusted)
      snprintf(msg, 200, "parameter %u points to %s in the function but not in the pointer type",
               i + 1, a.inner_kind == LENDLE_PK_OWN ? "an owned pointer" : "a borrowed pointer");
    // a slot of raw pointers is not a slot of borrows (h79)
    else if (a.slot && b.slot &&
             (a.inner_kind == LENDLE_PK_RAW) != (b.inner_kind == LENDLE_PK_RAW) && !trusted)
      snprintf(msg, 200, "parameter %u points to %s in the function but not in the pointer type",
               i + 1,
               a.inner_kind == LENDLE_PK_RAW ? "a raw pointer" : "an owned or borrowed pointer");
    // drop and uninit change what the caller's struct holds afterwards
    else if (a.is_drop != b.is_drop || a.is_uninit != b.is_uninit || a.is_clear != b.is_clear) {
      const char *what = a.is_drop != b.is_drop     ? "a drop"
                         : a.is_clear != b.is_clear ? "a clear"
                                                    : "an uninit";
      bool in_fn = a.is_drop != b.is_drop     ? a.is_drop
                   : a.is_clear != b.is_clear ? a.is_clear
                                              : a.is_uninit;
      snprintf(msg, 200, "parameter %u is %s parameter in the %s but not in the %s", i + 1, what,
               in_fn ? "function" : "pointer type", in_fn ? "pointer type" : "function");
    } else if (a.when != b.when)
      snprintf(msg, 200,
               "parameter %u's effect depends on success (on_ok/on_err) differently in the "
               "function and the pointer type",
               i + 1);
  }
  // what makes a function a region function: opening or releasing one
  // (no pointer type says so), or keeping region memory a 'region parameter
  // is given (not the arena of a 'region result, which may be local) (h46)
  bool rres = f->rlt == T->s_region;
  for (uint32_t j = 0; j < f->rargs.n; j++)
    rres = rres || idlist_get(&f->rargs, j) == T->s_region;
  if (!msg[0] && (f->mark || f->release) && !(t->mark && f->mark) && !(t->release && f->release))
    snprintf(msg, 200, "it %s regions (%s), which a call through the pointer can't",
             f->mark ? "opens" : "releases", f->mark ? "region_mark" : "region_release");
  for (uint32_t i = 0; i < f->np && i < t->np && !msg[0] && !rres; i++)
    if (ann_borrow(anns_ref(&f->params, i)) && i32s_get(&f->plt, i) == T->s_region &&
        i32s_get(&t->plt, i) != T->s_region)
      snprintf(
          msg, 200,
          "parameter %u needs region memory ('region) in the function but not in the pointer type",
          i + 1);
  struct ann a = f->ret, b = t->ret;
  // (a raw result may be read as raw only; a borrow may be read as raw)
  if (!msg[0] && a.is_ptr && b.is_ptr && !a.fn_ptr && !b.fn_ptr && a.kind != LENDLE_PK_NONE &&
      b.kind != LENDLE_PK_NONE &&
      ((a.kind == LENDLE_PK_RAW || b.kind == LENDLE_PK_RAW)
           ? a.kind != b.kind && (b.kind != LENDLE_PK_RAW || a.kind == LENDLE_PK_OWN)
           : ((a.kind == LENDLE_PK_OWN) != (b.kind == LENDLE_PK_OWN) ||
              (a.kind == LENDLE_PK_REF && b.kind == LENDLE_PK_MUT))))
    snprintf(msg, 200, "it returns %s but the pointer type returns %s", kind_word(a.kind),
             kind_word(b.kind));
  // another shape (a different number of parameters, a pointer where the
  // other has none): nothing lines up to compare. A function pointer value
  // converted so may be any function (GLib's GCallback, a registry of
  // void (*)(void)): which one can't be told, so its conversion to the
  // pointer type it is called through is [untracked-fnptr]. A function
  // named in the conversion is an error when either side says anything
  // (b15).
  if (!msg[0] && !trusted) {
    bool same = f->np == t->np && fs->variadic == ts->variadic && f->ret.is_ptr == t->ret.is_ptr;
    uint32_t at = 0;
    for (uint32_t i = 0; i < f->np && same; i++, at = i)
      same = anns_ref(&f->params, i)->is_ptr == anns_ref(&t->params, i)->is_ptr &&
             anns_ref(&f->params, i)->fn_ptr == anns_ref(&t->params, i)->fn_ptr;
    if (!same) {
      if (strcmp(ir_str(T->tu->strs, fs->name), "function pointer") == 0) {
        diag_error(D, loc, LENDLE_D_UntrackedFnConv, 1,
                   "a value of a function pointer type of another shape", NULL);
        return;
      }
      if (fs->annotated || ts->annotated) {
        if (f->np != t->np)
          snprintf(msg, 200, "it takes %u parameter%s but the pointer type takes %u", f->np,
                   f->np == 1 ? "" : "s", t->np);
        else if (fs->variadic != ts->variadic)
          snprintf(msg, 200, "it is %svariadic but the pointer type is %s",
                   fs->variadic ? "" : "not ", ts->variadic ? "" : "not");
        else if (f->ret.is_ptr != t->ret.is_ptr)
          snprintf(msg, 200, "it returns %s but the pointer type returns %s",
                   f->ret.is_ptr ? "a pointer" : "no pointer",
                   t->ret.is_ptr ? "a pointer" : "no pointer");
        else
          snprintf(msg, 200, "parameter %u is %s in the function but %s in the pointer type",
                   at + 1, anns_ref(&f->params, at)->is_ptr ? "a pointer" : "not a pointer",
                   anns_ref(&t->params, at)->is_ptr ? "a pointer" : "not a pointer");
      }
    }
  }
  // borrows tied to a parameter or the result: a function pointer type
  // can't say them (it has no parameter names), so calls through it
  // would be checked against something else
  bool ties = f->ret_tied;
  for (uint32_t i = 0; i < f->np; i++)
    ties = ties || i32s_get(&f->tie, i) >= 0 || i32s_get(&f->itie, i) >= 0 ||
           i32s_get(&f->atie, i) >= 0;
  if (!msg[0] && ties && !trusted)
    snprintf(msg, 200, "it ties borrows to its parameters or its result (ref(p), ref(return)), "
                       "which a function pointer type can't say");
  if (msg[0])
    diag_error(D, loc, LENDLE_D_FnPtrMismatch, 2, ir_str(T->tu->strs, f->name), msg);
}

// ---------------------------------------------------------------------------
// Entry point

int lendle_check(const struct lendle_tu *tu, const struct lendle_options *opts) {
  struct arena *A = arena_new();
  // On the heap rather than a local: then the checker makes sure D->seen
  // is freed before D (a local struct passed by mut isn't leak-checked).
  struct diags *D = calloc(1, sizeof *D);
  if (!D) {
    fputs("lendle: out of memory\n", stderr);
    exit(1);
  }
  D->emit = opts->emit;
  D->ctx = opts->ctx;
  D->quiet = tu->loc_unchecked;
  struct LT(tuctx, _) T = {0};
  T.tu = tu;
  T.s_static = find_str(tu, "static");
  T.s_region = find_str(tu, "region");
  T.s_under = find_str(tu, "_");
  T.s_return = find_str(tu, "return");
  if (T.s_return < 0)
    T.s_return = -0x7ffffff5; // (matches nothing: no -1000 that another absent name has)
  T.debug = opts->debug;
  T.profile = opts->profile;
  struct LT(sigs, _) sigs = sigs_new(A, tu->sigs.n + 1);
  for (uint32_t i = 0; i < tu->sigs.n; i++)
    build_sig(A, &T, ir_sig(tu->sigs, i), sigs_at(&sigs, i));
  T.sigs = sigs;

  double t0 = prof_now();
  for (uint32_t i = 0; i < tu->decls.n; i++)
    check_decl(&T, D, ir_decl(tu->decls, i));
  {
    // owned fields nested past what the walks follow (the first record
    // past the limit only: the ones holding it are past it too)
    struct LT(u16s, _) memo = u16s_znew(A, tu->records.n + 1);
    for (uint32_t i = 0; i < tu->decls.n; i++) {
      const struct lendle_decl *d = ir_decl(tu->decls, i);
      if (d->kind != LENDLE_DECL_RECORD || own_depth(tu, d->rec, &memo, 0) <= NEST_MAX + 1)
        continue;
      const struct lendle_record *R = ir_record(tu->records, d->rec);
      bool inner = false;
      for (uint32_t k = 0; k < R->fields.n && !inner; k++) {
        lendle_id ft = ir_field(tu->fields, ir_id(R->fields, k))->type;
        inner = ft >= 0 && !ir_type(tu->types, ft)->is_ptr && ir_type(tu->types, ft)->rec >= 0 &&
                own_depth(tu, ir_type(tu->types, ft)->rec, &memo, 0) > NEST_MAX + 1;
      }
      if (!inner)
        diag_error(D, d->loc, LENDLE_D_NestDepth, 2, ir_str(tu->strs, R->name), "64");
    }
  }
  for (uint32_t i = 0; i + 2 < tu->fnconv.n; i += 3) {
    // a function pointer value whose type lendle can't read (fail closed)
    if (ir_id(tu->fnconv, i + 1) < 0) {
      diag_error(D, (lendle_loc)ir_id(tu->fnconv, i), LENDLE_D_UntrackedFnConv, 1, "this value",
                 NULL);
      continue;
    }
    check_fnconv(A, &T, D, (lendle_loc)ir_id(tu->fnconv, i), ir_id(tu->fnconv, i + 1),
                 ir_id(tu->fnconv, i + 2));
  }
  prof_add(P_DECLS, prof_now() - t0);

  for (uint32_t i = 0; i < tu->fns.n; i++) {
    const struct lendle_fn *fn = ir_fn(tu->fns, i);
    if (T.debug)
      fprintf(stderr, "== %s\n", ir_str(tu->strs, fn->name));
    analyze_fn(A, &T, D, fn);
  }
  if (T.profile)
    prof_print(tu->fns.n);
  int errors = D->errors;
  free(D->seen);
  free(D);
  arena_free(A);
  return errors;
}
