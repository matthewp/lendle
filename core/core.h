// Shared definitions of the checker core (C). See lendle_ir.h for the IR.
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "arena.h"
#include "lendle_ir.h"
#include "lendle.h"
#include "slices.h"

// ---------------------------------------------------------------------------
// Sets of small integers (loan ids, region ids, variables): sorted and
// immutable once built, so values and states can share them. NULL is the
// empty set.

struct iset {
  uint32_t n;
  int32_t v[];
} slice(v, n);

// Element i of a set (i < its size), and of one being filled in.
slice_impl(iset) static inline int32_t iset_get(const struct iset *s, uint32_t i) {
  if (i >= s->n)
    slice_oob();
  return s->v[i];
}
lifetimes(a) slice_impl(iset) static inline int32_t *mut(a) iset_at(struct iset *mut(a) s,
                                                                    uint32_t i) {
  if (i >= s->n)
    slice_oob();
  return &s->v[i];
}
slice_impl(iset) bool iset_has(const struct iset *s, int32_t x);
slice_impl(iset) bool iset_eq(const struct iset *a, const struct iset *b);
static inline uint32_t iset_size(const struct iset *s) { return s ? s->n : 0; }
slice_impl(iset) const struct iset *iset_one(const struct arena *A, int32_t x);
// A set of n elements to fill in (sorted, no duplicates).
lifetimes(r) slice_impl(iset) struct iset *mut(r) iset_new(const struct arena *ref(r) A,
                                                           uint32_t n);
lifetimes(r) slice_impl(iset) const struct iset *ref(r) iset_add(const struct arena *ref(r) A,
                                                                const struct iset *ref(r) s,
                                                                int32_t x);
lifetimes(r) slice_impl(iset) const struct iset *ref(r) iset_union(const struct arena *ref(r) A,
                                                                  const struct iset *ref(r) a,
                                                                  const struct iset *ref(r) b);

// A growable array of ints, and an array of them.
VEC(ivec, int32_t)
SLICE(ivecs, struct LT(ivec, r))
// Arrays of i32s (lists of lifetime names, by parameter).
SLICE(i32ss, struct LT(i32s, r))
// Sets, by index.
SLICE_PTR(isets, const struct iset *ref(r))

// ---------------------------------------------------------------------------
// What the annotations say about a type (lendle_type, unpacked).

struct ann {
  bool is_ptr, is_array, fn_ptr, pointee_const;
  uint8_t kind, inner_kind;
  lendle_id lt;  // lifetime name; see the LT_ constants
  lendle_id lt2; // ref(x, return): the lifetime it leaves with, LT_NONE if none
  lendle_id rec; // struct, -1 if none
  struct lendle_list args;
  bool is_uninit; // T *uninit: what it reaches is initialized through it
  bool is_drop;   // T *drop: the callee releases the owned fields it reaches
  bool is_clear;  // T *clear: ...and leaves them null (the struct stays usable)
  uint8_t when;   // enum lendle_when: the effect happens on success / failure only
  bool slot;      // it points to a (data) pointer, whose kind is inner_kind: a slot
};

// Lifetime names are string ids of the IR, or one of these.
enum {
  LT_NONE = -1,   // not a borrow
  LT_FAILED = -2, // elision failed ("?")
  // elided input lifetimes: LT_ELIDED - (param * 4096 + arg + 1); all print "_"
  LT_ELIDED = -3,
  // a parameter's lifetime named after it (ref(bk), bk a borrow whose own
  // lifetime is elided): LT_PNAME - (string id of the name); prints 'bk
  LT_PNAME = -0x20000000,
  // what an owned parameter owns, for the call (ref(bk), bk own):
  // LT_OWNP - (string id of the name); prints 'bk
  LT_OWNP = -0x30000000,
};
static inline bool lt_ownp(lendle_id l) { return l <= LT_OWNP && l > LT_OWNP - 0x0fffffff; }

enum { RA_NONE, RA_SAME, RA_COPY };

static inline bool ann_borrow(const struct ann *a) {
  return a->is_ptr && (a->kind == LENDLE_PK_REF || a->kind == LENDLE_PK_MUT);
}
static inline bool ann_own(const struct ann *a) {
  return a->is_ptr && a->kind == LENDLE_PK_OWN;
}
// A raw pointer (T *raw p): no ownership, no loan (docs/core.md, "Raw
// pointers").
static inline bool ann_raw(const struct ann *a) {
  return a->is_ptr && a->kind == LENDLE_PK_RAW && !a->fn_ptr;
}

// ---------------------------------------------------------------------------
// Function signatures, resolved: builtins and lifetime elision applied.

// B_SCANF: writes through the pointers in its variadic part.
// B_SEARCH: returns char * into its const char * argument (strchr).
// B_ZALLOC: calloc, the memory is zeroed. B_MEMSET: memset.
// B_STRTOL: strtol & co., *endptr points into the string.
// B_MEMMOVE: memmove, its two pointers may overlap (Rust's copy_within).
// B_STRTOK: strtok_r & strsep, *saveptr (*stringp) points into the string.
// B_NULLOWN: realpath & co., the result is owned when the parameter
// null_own is given NULL, else it points into that argument.
enum builtin { B_NONE, B_ALLOC, B_OWNRET, B_FREE, B_REALLOC, B_OUTOWN, B_SCANF, B_SEARCH,
               B_ZALLOC, B_MEMSET, B_STRTOL, B_MEMMOVE, B_STRTOK, B_NULLOWN };

// What a callee lendle can't check may keep of a pointer argument after
// the call (docs/core.md, "Calls lendle can't see"): the pointer itself
// and what it points to (KEEP_SELF), or only the pointers stored in what
// it points to (KEEP_CONTENTS: timer_create's sigevent). A kept pointer
// must live for the whole program, or be an owner, which moves in.
enum keep { KEEP_NONE, KEEP_CONTENTS, KEEP_SELF };

// A status that is 0 on success and -1 on failure, nothing else (a C
// library function's: getifaddrs): sig.ok_rel beyond enum lendle_rel's,
// so any test of it, == 0, != 0, < 0, >= 0, == -1, tells the outcome.
enum { REL_ZERO_OR_M1 = LENDLE_REL_GE + 1 };

// ---------------------------------------------------------------------------
// The contract's primitives (docs/core.md): what a call does to what a
// parameter reaches, so what its body may assume at entry and must ensure
// at each return. Every per-parameter annotation (own, uninit, drop,
// clear, T *own *out, on_ok, on_err) lowers to one of these, and call()
// and the body (entry_state, exit_checks) read the same table.
//
// A parameter's "contents" are the owned fields of the struct it points
// to (nested members included), or *p for a pointer to an owned (or an
// out-only borrowed) pointer.
enum pre {
  PRE_NONE,  // nothing required (an unannotated libc pointer: memcpy's dest)
  PRE_VALID, // the contents hold valid values (or NULL) at the call
  PRE_EMPTY, // they may be uninitialized, and must hold no owner (it would leak)
};
enum post {
  POST_NONE,      // not affected (a shared borrow; nothing to reach)
  POST_KEEP,      // still valid and still the caller's (perhaps replaced)
  POST_FILLED,    // set (init functions, out-parameters)
  POST_RELEASED,  // freed or moved out, invalid until set again (drop)
  POST_NULLED,    // freed and set to NULL (clear)
  POST_UNTOUCHED, // as at the call (the outcome an on_ok/on_err effect skips)
  POST_TAKEN,     // the parameter itself: moved into the callee (own)
};
enum { OK_SIDE, ERR_SIDE };
struct effect {
  uint8_t self[2]; // the parameter's own value, on success / failure: TAKEN,
                   // UNTOUCHED (on_ok/on_err), or NONE (not owned)
  uint8_t pre;     // the contents at the call
  uint8_t post[2]; // the contents afterwards, on success / failure
  bool out;        // the contents are *p (else fields)
};

// What an effect does on one side (OK_SIDE or ERR_SIDE).
static inline uint8_t eff_self(const struct effect *e, int side) {
  return side == ERR_SIDE ? e->self[1] : e->self[0];
}
static inline uint8_t eff_post(const struct effect *e, int side) {
  return side == ERR_SIDE ? e->post[1] : e->post[0];
}

SLICE(anns, struct ann)
SLICE(effects, struct effect)

// A list of lifetime names the core made up (resolved elisions), built in
// an i32s and then read only.
struct lifetimes(r) idlist {
  const lendle_id *ref(r) v;
  uint32_t n;
} slice(v, n);

lifetimes(r) slice_impl(idlist) static inline lendle_id idlist_get(const struct LT(idlist, r) *l,
                                                                   uint32_t i) {
  if (i >= l->n)
    slice_oob();
  return l->v[i];
}
lifetimes(r) slice_impl(idlist, i32s) static inline struct LT(idlist, r)
    idlist_of(struct LT(i32s, r) s) {
  struct LT(idlist, r) l = {0};
  l.v = s.v;
  l.n = s.n;
  return l;
}
// One name (x outlives the list), and the names an ivec holds now.
lifetimes(r) slice_impl(idlist) static inline struct LT(idlist, r)
    idlist_one(const lendle_id *ref(r) x) {
  struct LT(idlist, r) l = {0};
  l.v = x;
  l.n = 1;
  return l;
}
lifetimes(a, r) slice_impl(idlist, ivec) static inline struct LT(idlist, a)
    idlist_ivec(const struct LT(ivec, r) *ref(a) v) {
  struct LT(idlist, a) l = {0};
  l.v = v->v;
  l.n = v->n;
  return l;
}
SLICE(idlists, struct LT(idlist, r))

// The per-parameter arrays have np + 1 elements.
struct lifetimes(r) sig {
  lendle_id name;
  uint32_t np;
  struct LT(anns, r) params;
  struct LT(i32s, r) plt;             // resolved lifetime of each borrowed parameter
  // resolved lifetime of the borrowed pointer each parameter points to
  // (T *ref(a) *out: a), LT_NONE if it doesn't point to one
  struct LT(i32s, r) ilt;
  struct LT(idlists, r) pargs; // resolved struct lifetime arguments
  // Borrows tied to a parameter by name (ref(bk), docs/core.md): by
  // parameter, the parameter its own borrow (tie), the pointer it points
  // to (itie) or a struct lifetime argument (atie) borrows from, else -1
  struct LT(i32s, r) tie;
  struct LT(i32s, r) itie;
  struct LT(i32s, r) atie;
  // ...and to the result (ref(return), an owned result): by parameter,
  // what it points to borrows from the result (retout); ref(x, return),
  // in and out (inout: the caller's pointer is always replaced)
  struct LT(bools, r) retout;
  struct LT(bools, r) inout;
  bool ret_tied, ret_tie_mut; // some parameter borrows from the owned result (mutably)
  // a tie the contract can't have (enum tie_err), for check_decl: the slot
  // (a parameter, or np for the result) and the parameter it names
  uint8_t tie_err;
  int32_t tie_slot, tie_param;
  struct ann ret;
  lendle_id rlt;
  lendle_id rilt; // a pointer result that points to a borrow: that borrow's lifetime
  struct LT(idlist, r) rargs;
  bool variadic, mark, release, region_global, elision_failed;
  bool system;    // declared in a system header (trusted)
  uint8_t format; // enum lendle_format
  uint8_t builtin;
  bool ret_inferred; // the result is an unannotated pointer, read as a borrow
  uint8_t ret_arg0;  // libc's memcpy, strcpy, ...: the result is the first argument
                     // (RA_SAME; RA_COPY: memcpy, memmove, which copy memory into it)
  uint8_t ret_fail;  // ...whose lifetime couldn't be inferred: RET_NO_INPUT, RET_SEVERAL
  // Status-correlated effects: success is `result ok_rel ok_k` (a pointer
  // result: != NULL); `status` if some parameter's effect depends on it
  bool status;
  int32_t take; // B_FREE / B_REALLOC: the parameter freed or taken, else -1
  // B_STRTOL / B_STRTOK: the T ** parameter written, and the parameter
  // whose string it then points into (-1: only its own old value)
  int8_t out_i, out_src;
  uint8_t ok_rel;
  int64_t ok_k;
  // What an owned result points to (enum ret_mem): the contract's promise
  // about the memory, which callers rely on and a checked body is held to
  uint8_t ret_mem;
  struct LT(effects, r) eff; // by parameter: its contract, lowered
  // by parameter: what the callee may keep of its argument (enum keep);
  // va_keep: of the pointers passed in its `...`, KEEP_SELF
  struct LT(u8s, r) keep;
  bool va_keep;
  int8_t null_own; // B_NULLOWN: the parameter whose NULL makes the result owned
};

SLICE(sigs, struct LT(sig, r))

enum { RET_OK, RET_NO_INPUT, RET_SEVERAL };
enum tie_err { TE_NONE, TE_NOT_PTR, TE_RAW, TE_OWN_OUT, TE_CYCLE, TE_RETURN_INPUT, TE_RETURN_RESULT,
               TE_INOUT, TE_FNPTR };
// RM_FRESH: new memory whose owned fields hold nothing (malloc, alloc_like);
// RM_ZEROED: new zeroed memory, owned fields NULL (calloc, zalloc_like);
// RM_UNLESS_GIVEN: fresh when the call is given no owner (a 'void *own'
// result: xmalloc(n), xrealloc(NULL, n); realloc).
enum ret_mem { RM_NONE, RM_FRESH, RM_ZEROED, RM_UNLESS_GIVEN };

// ---------------------------------------------------------------------------
// Diagnostics: deduplicated by (location, kind, arguments), suppressed inside
// unsafe blocks; notes attach to the last error.

struct diags {
  lendle_emit_fn emit;
  void *ref(static) ctx;
  struct lendle_bytes quiet; // by location: 1 unsafe { }, 2 an unsafe statement
  uint64_t *own seen;        // open addressing, 0 = empty (cap of them)
  uint32_t nseen, cap;
  bool last;
  int errors;
} slice(seen, cap);

bool diag_unchecked(const struct diags *D, lendle_loc loc);
// A struct lendle can't see into, or a typedef name for void: what a
// library's handle points to (enum keep).
bool type_opaque(const struct lendle_tu *tu, lendle_id t);
// Memory of type t may hold a data pointer (enum keep).
bool type_holds_ptr(const struct lendle_tu *tu, lendle_id t, uint32_t depth);
bool diag_error(struct diags *D, lendle_loc loc, int kind, int nargs,
                const char *a0, const char *a1);
void diag_note(struct diags *D, lendle_loc loc, int kind, int nargs,
               const char *a0, const char *a1);

// ---------------------------------------------------------------------------
// The translation unit being checked.

struct lifetimes(r) tuctx {
  const struct lendle_tu *ref(r) tu;
  struct LT(sigs, r) sigs; // by lendle_sig id
  lendle_id s_static, s_region, s_under;    // string ids of "static", "region", "_"
  lendle_id s_return;                       // ...and "return" (ref(return))
  bool debug, profile;
};

lifetimes(r) struct ann ann_of(const struct LT(tuctx, r) *T, lendle_id type);
lifetimes(r) const char *ref(r) lt_name(const struct LT(tuctx, r) *T, lendle_id lt);

// Analyse one function body (analyze.c).
lifetimes(r) void analyze_fn(const struct arena *A, const struct LT(tuctx, r) *T,
                             struct diags *D, const struct lendle_fn *ref(r) fn);

// Profile counters (--profile).
enum { P_LIVE, P_FIX, P_REPORT, P_JOIN, P_TRANSFER, P_SCOPE, P_DECLS, P_COUNT };
void prof_add(int k, double seconds);
double prof_now(void);
