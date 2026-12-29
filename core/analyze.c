// Per-function analysis: liveness, then a forward dataflow over the CFG to
// a fixpoint, then a reporting pass over the fixed point.
//
// The state at each point holds:
//   * the ownership state of each owned place (a may-set of uninit, init,
//     moved, freed, null and unknown),
//   * per variable, the set of loans its value may carry: "outer" for the
//     pointer itself, "inner" for borrows stored inside what it points to
//     or inside a struct value,
//   * the integer tags from region_mark calls (marks),
//   * per local borrow of a struct or pointer, the places it points to
//     (alias), so a field moved or freed through it is moved or freed in
//     the original too, and
//   * the stack of open regions.
//
// A loan is created when a value flows into a ref/mut destination (a
// variable, a parameter, a return value). A loan is in scope at a point
// when some variable that is live after that point may hold it:
// non-lexical lifetimes, Polonius-style, from loan sets instead of region
// variables. Every access (read, write, move, free, borrow, storage end,
// region release) is checked against the loans in scope.
//
// Calls are checked against the callee's signature only. Lifetime names
// in a signature unify the loans flowing in through parameters with that
// name, and those flow out through the return value (and into mut
// parameters whose pointee struct carries that lifetime).
//
// Memory: everything lives in the function's arena region. Sets are
// immutable and shared; states are arrays reused in place.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core.h"


// ---------------------------------------------------------------------------
// Ownership bits, places, loans, values, states

enum { UNINIT = 1, INIT = 2, MOVED = 4, FREED = 8, NUL = 16, UNKNOWN = 32 };
// The owners an element of many (struct place, loose) stands for: some
// element was moved out or freed at some point (sticky, unlike MOVED and
// FREED, which a store into an element clears; see set_own1).
enum { RELEASED = 64 };
// with UNINIT: a bitwise copy of another owner (a struct copied out of a
// shared borrow, f25), for the message
enum { COPIED = 128 };
// How deep the walks over a struct's owned fields go (members nested by
// value, and owned pointers with entries below them). By-value nesting
// can't be cyclic, so this only stops pathological input; every walk uses
// the same limit, so a field one walk sees, all of them see.
enum { FIELD_DEPTH = 64 };
enum { VALID = INIT | NUL | UNKNOWN };

// A place is a local variable and a path of projections, interned as a
// trie: (parent, projection) -> id. Root places have the variable's id.
enum { PK_ROOT, PK_DEREF, PK_FIELD, PK_INDEX };

struct place {
  int32_t parent, root, field;
  lendle_id type;  // its type (for the annotations)
  int32_t ord; // order of first ownership lookup, -1 if none yet
  uint16_t depth;
  uint8_t pk;
  bool has_deref;
  bool has_child; // some place extends it (else nothing is below it)
  // an element of an array of more than one owner (or of structs that
  // hold owners), or below one: one place stands for every element, so
  // its ownership state isn't tracked (README, "Arrays of owners"): it
  // may hold an owner or not. (An element of a one-element array, the
  // `typedef struct sb sb_t[1];` idiom, is tracked: it is the only one.)
  // Elements reached through a pointer used as an array (arr, below) are
  // the same: one summary place for every element (docs/core.md,
  // "Elements of many").
  bool loose;
  // an element of an array of more than one, or what a pointer used as an
  // array points to, or below one: one place stands for many, so what is
  // known about it is a summary (alias entries only grow; see loose)
  bool many;
  // a pointer place this function uses as an array (indexes with anything
  // but the constant 0, steps, offsets, or copies to or from one that is):
  // what it points to is many elements (find_array_ptrs)
  bool arr;
  uint8_t pk0; // its first projection (PK_ROOT for a variable): p_proj(p, 0) in O(1)
  // reached through a raw pointer (docs/core.md, "Raw pointers"): only
  // unsafe code names it, and nothing about it is tracked (no ownership
  // state, no duties, no loans or aliases kept for what is stored there)
  bool rawd;
};

VEC(places, struct place)

struct loan {
  int32_t place;  // borrowed place, -1 for parameter and region loans
  int32_t region; // region loan: the region, else -1
  int32_t param;  // parameter loan: the parameter's variable, else -1
  lendle_id lt;       // parameter loan: its lifetime
  lendle_loc loc;
  bool mut;
};

VEC(loans, struct loan)

struct lkey {
  int32_t tag, a, b, c;
};

VEC(lkeys, struct lkey)

// Ownership state of one place; states keep them sorted by ord.
// ver: a call site (1..255) whose status-correlated effect produced bits,
// which are okb on success and errb on failure (see refine_status); any
// other write sets it back to 0.
struct ownent {
  int32_t ord;
  lendle_loc where; // last move / free
  uint8_t bits;
  uint8_t ver, okb, errb;
  // moved out or freed through an exact alias, spelled as this place
  // (`e = *slot` with slot == &t->head: *slot), whose pointer hasn't
  // changed since; a store through that spelling puts it back (f29).
  // -1 if not, or not on every path
  int32_t via;
};

VEC(ownvec, struct ownent)

// variable -> set (loans or region tags), sorted by variable
struct lifetimes(r) vent {
  int32_t var;
  const struct iset *ref(r) s;
};

VEC(vmap, struct LT(vent, r))

struct lifetimes(r) state {
  bool reached;
  struct LT(ownvec, r) owned;
  struct LT(ivec, r) fresh; // pointee fields uninitialized (malloc'd)
  struct LT(ivec, r) zeroed; // pointee memory all zero (calloc'd, memset)
  struct LT(vmap, r) outer, inner, marks;
  struct LT(vmap, r) alias; // borrow variable -> places it points to (place ids)
  struct LT(vmap, r) same;  // borrow variable -> the owned pointer place it equals
  // variable -> the call sites its value is the status of ({0}: something
  // else on some path), and what this function's own result would be if it
  // returned it ({OUT_OK} or {OUT_ERR}; none: unknown)
  struct LT(vmap, r) status, okv;
  // borrow variable -> loans to drop from its set when status-correlated
  // call site s is decided (an on_ok T *ref(a) *uninit out): -s, then
  // 2*loan for those gone on success, 2*loan+1 for those gone on failure
  struct LT(vmap, r) stl;
  struct LT(ivec, r) regions;
};

SLICE(states, struct LT(state, r))

enum { V_UNKNOWN, V_NULL, V_SCALAR, V_OWN, V_BORROW, V_RAW };
enum { CALLEE_NONE = -1, CALLEE_FNPTR = -2 };

// The abstract value of an expression.
struct lifetimes(r) absval {
  uint8_t k;
  bool has_place; // value read from `place` (a move source)
  bool has_addr;  // &addr, or an array decayed to a pointer
  bool derived;   // pointer arithmetic on the place's value
  bool own_temp;  // owned pointer from a call, not held anywhere
  bool fresh;     // ...from an allocator
  bool own_struct; // struct value from a call: its owned fields hold values
  bool zeroed;     // owned pointer from calloc: what it points to is zero
  uint8_t bits;
  int32_t place, addr;
  struct ann ann;
  const struct iset *ref(r) outer;
  const struct iset *ref(r) inner;
  const struct iset *ref(r) marks;
  int32_t inner_owner;
  lendle_id callee;
  int32_t arm_a, arm_b; // c ? a : b: the arms' nodes (each is moved/borrowed), else -1
  const struct iset *ref(r) status; // the call sites it is the status of (see state)
  uint8_t okc; // OUT_OK / OUT_ERR: as this function's result, success or failure
  uint8_t untracked; // UT_*: read from (or the address of) storage with no place
  bool decayed;      // has_addr: an array decayed to a pointer (to its elements)
  // an owned result some out-parameter borrows from (ref(return)): that
  // borrow's result loan, which becomes a borrow of where the result is
  // stored (res_bind), else -1
  int32_t rloan;
  bool rawp; // a raw pointer (T *raw): made a borrow or an owner only in unsafe code
};

SLICE(absvals, struct LT(absval, r))

// Outcomes of a status (enum lendle_rel tests, see outcome()).
enum { OUT_UNKNOWN, OUT_OK, OUT_ERR };

enum { A_READ, A_READSHALLOW, A_WRITE, A_ASSIGN, A_MOVE, A_FREE, A_BORROWSHARED, A_BORROWMUT };

// Where an owned value goes, for the error message.
enum { DEST_PLACE, DEST_PARAM, DEST_RETURN, DEST_GLOBAL };
struct dest {
  int kind;
  int32_t id; // the place, or the callee's name
};

// The analysis of one function.
struct lifetimes(r) fa {
  const struct arena *ref(r) A;
  const struct LT(tuctx, r) *ref(r) T;
  const struct lendle_tu *ref(r) tu;
  const struct lendle_fn *ref(r) fn;
  struct lendle_nodes nodes;
  struct lendle_blocks blocks;
  struct lendle_vars vars;
  const struct LT(sigs, r) *ref(r) sigs;
  const struct LT(sig, r) *ref(r) self;
  struct diags *mut(r) D;
  struct LT(anns, r) vann; // by var: its annotation, defaults applied

  struct LT(places, r) places;
  struct LT(i32s, r) phash; // place ids, -1 = empty
  struct LT(ivec, r) ord_place; // ord -> place

  struct LT(loans, r) loans;
  struct LT(lkeys, r) lkeys;
  struct LT(ivec, r) lroot; // by loan: the variable its place derefs through, else -1
  struct LT(i32s, r) lhash;

  struct LT(i32s, r) region_of; // by node
  struct LT(ivec, r) region_locs;

  struct LT(u8s, r) deref_loans; // by var: a loan's place derefs through it
  // by var v: the variables whose loan sets may hold a loan through v (so
  // reassigning v only revisits those), or all of them (holders_all)
  struct LT(ivecs, r) holders;
  struct LT(u8s, r) holders_all;
  struct LT(u8s, r) rec_owns;    // by record: 0 not known yet, 1 no owned fields, 2 some

  struct LT(absvals, r) vals; // by node
  struct LT(u8s, r) has_val;
  // by node: its value is a raw pointer however it is computed
  // (raw_source: through casts, arithmetic, an integer), so it carries no
  // loan and names no place to alias (h80, k12, b16); empty if none is
  struct LT(u8s, r) rawn;
  bool any_via; // some ownent.via was set (put_back_taken)
  // by call node: the call it is an argument of (innermost), and which
  // argument, else -1
  struct LT(i32s, r) call_parent;
  struct LT(u32s, r) call_arg;
  // loans held by argument values of the calls being made (not in any
  // variable, but alive until the call they are passed to returns)
  const struct iset *ref(r) held;
  const struct iset *ref(r) held_own; // ...by the call's own arguments: they
                                      // only stop moves (borrows are checked
                                      // against the other arguments in call)
  lendle_loc held_loc;
  // the callee a kept argument goes to (check_kept), and whether through
  // its `...`
  lendle_id kept_callee;
  bool kept_va;
  const struct iset *ref(r) access_except; // loans access() doesn't check against
  bool moving_fresh; // the move being made returns fresh memory (sig->ret_mem)
  bool lend_uninit; // the borrow being made is for a T *uninit parameter: its
                    // owned fields may be moved out (it fills them in)

  // liveness
  uint32_t nwords;
  struct LT(u64s, r) live_in;  // by block, nwords each
  struct LT(u64s, r) live_out;
  struct LT(u32s, r) estart;   // first element of each block
  struct LT(i32s, r) gen_var;  // by element
  struct LT(i32s, r) gen_node;
  struct LT(i32s, r) def_var;
  struct LT(ivec, r) order;  // reverse post-order

  // per element context
  bool reporting, reported_mismatch, has_live_after;
  struct LT(u64s, r) cur; // live after the current element
  int32_t cur_block;
  uint32_t cur_idx;
  int32_t def_cur;

  // scratch
  struct LT(ivec, r) scope_loan, scope_var; // loans in scope, by loan
  struct LT(u32s, r) loan_stamp;
  struct LT(i32s, r) loan_var; // by loan: the variable in_scope found it in
  uint32_t stamp;
  struct LT(i32s, r) sort_l; // scratch for in_scope's sort
  struct LT(i32s, r) sort_v;
  struct LT(u32s, r) block_stamp;
  uint32_t bstamp;
  struct LT(u32s, r) var_stamp;
  uint32_t vstamp;
  struct LT(ivec, r) queue;
  struct LT(ownvec, r) jscratch;

  // status-correlated effects: call sites by node (1..255, 0: none yet)
  // and back, and how each block's return ends (OUT_*, or a call site
  // whose status it returns as its own, negated)
  struct LT(u8s, r) site_of;
  struct LT(u8s, r) stvar; // per variable: has held a call's status
  // per variable: a parameter with an exit obligation (uninit, drop,
  // clear, an out-parameter) that the body points elsewhere: an error
  // (fail closed, h66), and its exit checks are skipped
  struct LT(u8s, r) repointed;
  // a status turned into a flag (`bool failed = f(..) != 0;`): per
  // variable, the test it holds (REL of the status against flag_k; 0 if
  // none, FLAG_MIXED if it is assigned in other ways too), and per node,
  // the comparisons whose value carries the status into one (f12)
  struct LT(u8s, r) flag_rel;
  struct LT(i64s, r) flag_k;
  struct LT(u8s, r) flag_node;
  struct LT(i32s, r) site_node;
  uint32_t nsites;
  // a pseudo call site for this function's own status, in a function
  // that has one: a status local whose constant differs between the two
  // sides of a join (`rc = -1; ... rc = 0; out: return rc;`) is pending
  // on it, as if it were a call's result tested by the function's caller
  // (f18). 0: none.
  uint32_t self_site;
  struct LT(i32s, r) ret_out;

  // regions as an implicit lifetime (README, "Regions")
  struct LT(u8s, r) rec_region;  // by record: 0 not known yet, 1 reaches no 'region field, 2 does
  struct LT(u32s, r) rec_stamp;  // scratch for rec_reaches_region
  uint32_t rstamp;
  // the lifetimes this function's implicit 'region outlives: those of its
  // borrowed parameters whose pointee reaches a 'region field (Rust's
  // implied bounds: p: &'a T<'r> gives 'r: 'a)
  struct LT(ivec, r) r_out;

  // what a callee can write (call_forget_reached): by variable, whether the
  // address of something in it is taken anywhere in the function; by
  // record, a stamp when the callee can write its fields, or (slot) a
  // pointer to it kept anywhere it can write (index nrecords: a pointer to
  // something else); by type, visited
  struct LT(u8s, r) escaped;
  struct LT(u32s, r) wr_rec;
  struct LT(u32s, r) wr_slot;
  struct LT(u32s, r) wr_seen;
  uint32_t wstamp;
  bool wr_top;

  // borrows tied to a parameter or the result (docs/core.md)
  // by call node: where its result goes (RD_*), for a call whose owned
  // result an out-parameter borrows from
  struct LT(u8s, r) res_dest;
  // this function's parameters that borrow from its owned result
  // (ref(return)): what they point to counts as live to the end, so the
  // owner can't change under it, and each return checks it is inside what
  // is returned
  struct LT(ivec, r) retout;
  // variables (var * 2, +1: only what it points to) whose loans in_scope
  // leaves out: the call being made overwrites them (an uninit or in/out
  // out-parameter), so their old values don't outlive it
  struct LT(ivec, r) scope_skip;
};

// ---------------------------------------------------------------------------
// Small helpers

lifetimes(r) static struct ann type_ann(const struct LT(fa, r) *F, lendle_id type) {
  return ann_of(F->T, type);
}

lifetimes(r) static struct ann var_ann(const struct LT(fa, r) *F, int32_t v) {
  return anns_get(&F->vann, v);
}

lifetimes(r) static const char *ref(r) var_name(const struct LT(fa, r) *F, int32_t v) {
  struct lendle_vars vars = F->vars;
  return ir_str(F->tu->strs, ir_var(vars, v)->name);
}

lifetimes(r) static bool is_borrow_var(const struct LT(fa, r) *F, int32_t v) {
  struct ann a = var_ann(F, v);
  return ann_borrow(&a);
}

lifetimes(r) static bool is_param(const struct LT(fa, r) *F, int32_t v) {
  struct lendle_vars vars = F->vars;
  return ir_var(vars, v)->param >= 0;
}

// Parameter v is an out-only borrow out-parameter (T *ref(a) *uninit out):
// the function sets *out on every path (unless out is null), without
// reading it first, as with T *own *uninit.
lifetimes(r) static bool borrow_out_only(const struct LT(fa, r) *F, int32_t v) {
  struct lendle_vars vars = F->vars;
  if (v < 0 || ir_var(vars, v)->param < 0 || (uint32_t)ir_var(vars, v)->param >= F->self->np)
    return false;
  struct ann a = anns_get(&F->vann, v);
  return a.is_ptr && a.is_uninit && a.inner_kind != LENDLE_PK_OWN &&
         i32s_get(&F->self->ilt, ir_var(vars, v)->param) != LT_NONE;
}

// Bitsets: bit i of words W, or of row `row` of a table of nwords-word rows.
static bool bit_test(const struct u64s *w, uint32_t i) {
  return (u64s_get(w, i / 64) >> (i % 64)) & 1;
}
static void bit_set(struct u64s *w, uint32_t i) { *u64s_at(w, i / 64) |= (uint64_t)1 << (i % 64); }
static void bit_reset(struct u64s *w, uint32_t i) {
  *u64s_at(w, i / 64) &= ~((uint64_t)1 << (i % 64));
}
static bool row_test(const struct u64s *w, uint32_t nwords, uint32_t row, uint32_t i) {
  return bit_test(w, row * nwords * 64 + i);
}
// Words d[di, di + n) = s[si, si + n), all zero, or compared.
slice_impl(u64s) static void words_copy(struct u64s *d, uint32_t di, const struct u64s *s,
                                        uint32_t si, uint32_t n) {
  if ((uint64_t)di + n > d->n || (uint64_t)si + n > s->n)
    slice_oob();
  if (n)
    memcpy(d->v + di, s->v + si, n * sizeof(uint64_t));
}
slice_impl(u64s) static void words_zero(struct u64s *d, uint32_t di, uint32_t n) {
  if ((uint64_t)di + n > d->n)
    slice_oob();
  if (n)
    memset(d->v + di, 0, n * sizeof(uint64_t));
}
slice_impl(u64s) static bool words_eq(const struct u64s *a, uint32_t ai, const struct u64s *b,
                                      uint32_t bi, uint32_t n) {
  if ((uint64_t)ai + n > a->n || (uint64_t)bi + n > b->n)
    slice_oob();
  return n == 0 || memcmp(a->v + ai, b->v + bi, n * sizeof(uint64_t)) == 0;
}

lifetimes(r) static bool live_in_has(const struct LT(fa, r) *F, int32_t b, int32_t v) {
  return row_test(&F->live_in, F->nwords, (uint32_t)b, (uint32_t)v);
}

static uint32_t hash3(int32_t a, int32_t b, int32_t c) {
  uint64_t h = (uint64_t)(uint32_t)a * 0x9E3779B97F4A7C15ull;
  h ^= (uint64_t)(uint32_t)b * 0xC2B2AE3D27D4EB4Full + (h >> 29);
  h ^= (uint64_t)(uint32_t)c * 0x165667B19E3779F9ull + (h >> 31);
  return (uint32_t)(h ^ (h >> 32));
}

// ---------------------------------------------------------------------------
// Places

lifetimes(r) static void place_rehash(struct LT(fa, r) *F, uint32_t cap) {
  struct LT(i32s, r) h = i32s_new(F->A, cap);
  i32s_fill(&h, 0xff);
  for (uint32_t i = 0; i < F->places.n; i++) {
    if (places_ref(&F->places, i)->pk == PK_ROOT)
      continue;
    uint32_t k = hash3(places_ref(&F->places, i)->parent, places_ref(&F->places, i)->pk,
                       places_ref(&F->places, i)->field) &
                 (cap - 1);
    while (i32s_get(&h, k) >= 0)
      k = (k + 1) & (cap - 1);
    *i32s_at(&h, k) = (int32_t)i;
  }
  F->phash = h;
}

lifetimes(r) static int32_t place_new(struct LT(fa, r) *F) {
  places_resize(F->A, &F->places, F->places.n + 1);
  return (int32_t)F->places.n - 1;
}

// The place `p` projected by pk (and field).
lifetimes(r) static bool struct_owns(struct LT(fa, r) *F, const struct ann *a);

// Array field P (a place) is the last member of a struct reached through
// a pointer: the pre-C99 struct hack (`char *own items[1]` allocated
// longer), so its size says nothing about how many elements it has.
lifetimes(r) static bool trailing_array(const struct LT(fa, r) *F, int32_t p) {
  if (places_ref(&F->places, p)->pk != PK_FIELD || !places_ref(&F->places, p)->has_deref)
    return false;
  lendle_id rec = ir_field(F->tu->fields, places_ref(&F->places, p)->field)->rec;
  if (rec < 0)
    return false;
  struct lendle_list fs = ir_record(F->tu->records, rec)->fields;
  return fs.n && ir_id(fs, fs.n - 1) == places_ref(&F->places, p)->field;
}

// Set place C's many and loose flags from its parent's (see struct
// place): projection C is an element standing for many when it indexes an
// array of more than one (or of a size that says nothing: trailing_array),
// or dereferences a pointer used as an array.
lifetimes(r) static void elem_flags(struct LT(fa, r) *F, int32_t id) {
  int32_t parent = places_ref(&F->places, id)->parent;
  bool many = places_ref(&F->places, parent)->many, loose = places_ref(&F->places, parent)->loose,
       step = false;
  if (places_ref(&F->places, id)->pk == PK_INDEX) {
    lendle_id t = places_ref(&F->places, parent)->type;
    step =
        !(t >= 0 && ir_type(F->tu->types, t)->is_array && ir_type(F->tu->types, t)->count == 1) ||
        trailing_array(F, parent);
  } else if (places_ref(&F->places, id)->pk == PK_DEREF)
    step = places_ref(&F->places, parent)->arr;
  if (step) {
    many = true;
    if (!loose) {
      struct ann ea = type_ann(F, places_ref(&F->places, id)->type);
      loose = ann_own(&ea) || struct_owns(F, &ea);
    }
  }
  places_at(&F->places, id)->many = many;
  places_at(&F->places, id)->loose = loose;
}

lifetimes(r) static struct ann place_ann(const struct LT(fa, r) *F, int32_t p);

lifetimes(r) static int32_t place_child(struct LT(fa, r) *F, int32_t p, uint8_t pk,
                                        int32_t field) {
  if ((F->places.n + 1) * 2 > F->phash.n)
    place_rehash(F, F->phash.n ? F->phash.n * 2 : 256);
  uint32_t k = hash3(p, pk, field) & (F->phash.n - 1);
  while (i32s_get(&F->phash, k) >= 0) {
    int32_t q = i32s_get(&F->phash, k);
    if (places_ref(&F->places, q)->parent == p && places_ref(&F->places, q)->pk == pk &&
        places_ref(&F->places, q)->field == field)
      return q;
    k = (k + 1) & (F->phash.n - 1);
  }
  int32_t id = place_new(F);
  struct place c;
  c.parent = p;
  c.root = places_ref(&F->places, p)->root;
  c.field = field;
  c.ord = -1;
  c.depth = (uint16_t)(places_ref(&F->places, p)->depth + 1);
  c.pk = pk;
  c.has_deref = places_ref(&F->places, p)->has_deref || pk == PK_DEREF;
  c.has_child = false;
  c.pk0 = places_ref(&F->places, p)->depth == 0 ? pk : places_ref(&F->places, p)->pk0;
  places_at(&F->places, p)->has_child = true;
  if (pk == PK_FIELD)
    c.type = ir_field(F->tu->fields, field)->type;
  else {
    lendle_id t = places_ref(&F->places, p)->type;
    c.type = t >= 0 ? ir_type(F->tu->types, t)->pointee : -1;
  }
  c.arr = false;
  c.rawd = places_ref(&F->places, p)->rawd;
  if (pk == PK_DEREF && !c.rawd) {
    struct ann pa = place_ann(F, p);
    c.rawd = ann_raw(&pa);
  }
  *places_at(&F->places, id) = c;
  elem_flags(F, id);
  *i32s_at(&F->phash, k) = id;
  return id;
}

lifetimes(r) static int32_t p_deref(struct LT(fa, r) *F, int32_t p) {
  return place_child(F, p, PK_DEREF, -1);
}
lifetimes(r) static int32_t p_index(struct LT(fa, r) *F, int32_t p) {
  return place_child(F, p, PK_INDEX, -1);
}
lifetimes(r) static int32_t p_field(struct LT(fa, r) *F, int32_t p, int32_t f) {
  return place_child(F, p, PK_FIELD, f);
}

lifetimes(r) static uint32_t p_depth(const struct LT(fa, r) *F, int32_t p) {
  return places_ref(&F->places, p)->depth;
}
lifetimes(r) static int32_t p_root(const struct LT(fa, r) *F, int32_t p) {
  return places_ref(&F->places, p)->root;
}
lifetimes(r) static bool p_has_deref(const struct LT(fa, r) *F, int32_t p) {
  return places_ref(&F->places, p)->has_deref;
}

// The prefix of p with n projections.
lifetimes(r) static int32_t p_prefix(const struct LT(fa, r) *F, int32_t p, uint32_t n) {
  while (places_ref(&F->places, p)->depth > n)
    p = places_ref(&F->places, p)->parent;
  return p;
}

// Kind of projection k (0-based) of p.
lifetimes(r) static uint8_t p_proj(const struct LT(fa, r) *F, int32_t p, uint32_t k) {
  if (k == 0)
    return places_ref(&F->places, p)->pk0;
  return places_ref(&F->places, p_prefix(F, p, k + 1))->pk;
}

lifetimes(r) static bool is_prefix(const struct LT(fa, r) *F, int32_t a, int32_t b) {
  if (places_ref(&F->places, a)->root != places_ref(&F->places, b)->root ||
      places_ref(&F->places, a)->depth > places_ref(&F->places, b)->depth)
    return false;
  return p_prefix(F, b, places_ref(&F->places, a)->depth) == a;
}

lifetimes(r) static bool overlap(const struct LT(fa, r) *F, int32_t a, int32_t b) {
  return is_prefix(F, a, b) || is_prefix(F, b, a);
}

lifetimes(r) static struct ann place_ann(const struct LT(fa, r) *F, int32_t p) {
  if (places_ref(&F->places, p)->pk == PK_ROOT)
    return var_ann(F, p); // root places have the variable's id
  return type_ann(F, places_ref(&F->places, p)->type);
}

// The annotation of the value an lvalue node names: a variable's own
// (defaults applied), else its type's.
lifetimes(r) static struct ann node_ann(const struct LT(fa, r) *F, int32_t e) {
  const struct lendle_node *n = ir_node(F->nodes, e);
  if (n->kind == LENDLE_N_VAR && n->var >= 0)
    return var_ann(F, n->var);
  return type_ann(F, n->type);
}

// The annotation of lvalue node e that denotes place p (-1: none): the
// place's own, which for places reached from a parameter is what the
// contract says (a header's `T *own *uninit out` makes `*out` owned in a
// definition written `T **out`), unless a cast changed what it is.
lifetimes(r) static struct ann lval_ann(const struct LT(fa, r) *F, int32_t e, int32_t p) {
  struct ann n = node_ann(F, e);
  if (p < 0 || places_ref(&F->places, p)->pk == PK_ROOT)
    return n;
  struct ann a = place_ann(F, p);
  if (a.is_ptr != n.is_ptr || a.is_array != n.is_array || a.rec != n.rec ||
      a.fn_ptr != n.fn_ptr)
    return n;
  return a;
}

// Ownership entries are ordered by when the original checker would have
// numbered the place: its first ownership lookup.
lifetimes(r) static int32_t place_ord(struct LT(fa, r) *F, int32_t p) {
  if (places_ref(&F->places, p)->ord < 0) {
    places_at(&F->places, p)->ord = (int32_t)F->ord_place.n;
    ivec_push(F->A, &F->ord_place, p);
  }
  return places_ref(&F->places, p)->ord;
}

lifetimes(r) static int32_t ord_place(const struct LT(fa, r) *F, int32_t ord) {
  return ivec_get(&F->ord_place, ord);
}

// A growable string: n characters and a NUL in cap bytes at s (a slice
// type of the cap bytes; sb_add is its own).
struct lifetimes(r) sbuf {
  char *mut(r) s;
  size_t n, cap;
} slice(s, cap);

lifetimes(r) slice_impl(sbuf) static void sb_add(const struct arena *ref(r) A,
                                                 struct LT(sbuf, r) *b, const char *s) {
  size_t k = strlen(s);
  if (b->n + k + 1 > b->cap) {
    size_t cap = (b->n + k + 1) * 2;
    char *ns = arena_alloc(A, cap);
    if (b->n)
      memcpy(ns, b->s, b->n);
    b->s = ns;
    b->cap = cap;
  }
  memcpy(b->s + b->n, s, k + 1);
  b->n += k;
}

// x, x.f, x->f, *x, x[] as written.
lifetimes(r) static const char *ref(r) place_name(const struct LT(fa, r) *F, int32_t p) {
  if (p < 0)
    return "?";
  uint32_t n = places_ref(&F->places, p)->depth;
  struct LT(i32s, r) path = i32s_new(F->A, n + 1);
  for (int32_t q = p, i = (int32_t)n; i > 0; i--, q = places_ref(&F->places, q)->parent)
    *i32s_at(&path, i - 1) = q;
  // derefs not followed by a field print as leading stars
  struct LT(sbuf, r) b = {NULL, 0, 0};
  // (what a pointer used as an array points to prints as its elements,
  // p[] and p[].f)
  for (uint32_t i = 0; i < n; i++)
    if (places_ref(&F->places, i32s_get(&path, i))->pk == PK_DEREF &&
        !places_ref(&F->places, places_ref(&F->places, i32s_get(&path, i))->parent)->arr &&
        !(i + 1 < n && places_ref(&F->places, i32s_get(&path, i + 1))->pk == PK_FIELD))
      sb_add(F->A, &b, "*");
  sb_add(F->A, &b, var_name(F, places_ref(&F->places, p)->root));
  struct lendle_strs strs = F->tu->strs;
  for (uint32_t i = 0; i < n; i++) {
    uint8_t pk = places_ref(&F->places, i32s_get(&path, i))->pk;
    if (pk == PK_DEREF &&
        places_ref(&F->places, places_ref(&F->places, i32s_get(&path, i))->parent)->arr) {
      sb_add(F->A, &b, "[]");
    } else if (pk == PK_DEREF && i + 1 < n &&
               places_ref(&F->places, i32s_get(&path, i + 1))->pk == PK_FIELD) {
      sb_add(F->A, &b, "->");
      sb_add(F->A, &b,
             ir_str(strs,
                    ir_field(F->tu->fields, places_ref(&F->places, i32s_get(&path, i + 1))->field)
                        ->name));
      i++;
    } else if (pk == PK_FIELD) {
      sb_add(F->A, &b, ".");
      sb_add(
          F->A, &b,
          ir_str(strs,
                 ir_field(F->tu->fields, places_ref(&F->places, i32s_get(&path, i))->field)->name));
    } else if (pk == PK_INDEX) {
      sb_add(F->A, &b, "[]");
    }
  }
  return b.s;
}

// ---------------------------------------------------------------------------
// Loans and regions

lifetimes(r) static void loan_rehash(struct LT(fa, r) *F, uint32_t cap) {
  struct LT(i32s, r) h = i32s_new(F->A, cap);
  i32s_fill(&h, 0xff);
  for (uint32_t i = 0; i < F->loans.n; i++) {
    struct lkey k = lkeys_get(&F->lkeys, i);
    uint32_t j = hash3(k.tag * 7919 + k.a, k.b, k.c) & (cap - 1);
    while (i32s_get(&h, j) >= 0)
      j = (j + 1) & (cap - 1);
    *i32s_at(&h, j) = (int32_t)i;
  }
  F->lhash = h;
}

// The loan with this key, made by `make` if it is new.
enum { LK_RSUM = 5 }; // lkey tag of a region's summary loan (region_cap)

// The loan with KEY, or -1.
lifetimes(r) static int32_t loan_find(const struct LT(fa, r) *F, struct lkey key) {
  if (!F->lhash.n)
    return -1;
  uint32_t j = hash3(key.tag * 7919 + key.a, key.b, key.c) & (F->lhash.n - 1);
  while (i32s_get(&F->lhash, j) >= 0) {
    struct lkey k = lkeys_get(&F->lkeys, i32s_get(&F->lhash, j));
    if (k.tag == key.tag && k.a == key.a && k.b == key.b && k.c == key.c)
      return i32s_get(&F->lhash, j);
    j = (j + 1) & (F->lhash.n - 1);
  }
  return -1;
}

lifetimes(r) static int32_t loan_get(struct LT(fa, r) *F, struct lkey key,
                                     struct loan make) {
  if ((F->loans.n + 1) * 2 > F->lhash.n)
    loan_rehash(F, F->lhash.n ? F->lhash.n * 2 : 256);
  uint32_t j = hash3(key.tag * 7919 + key.a, key.b, key.c) & (F->lhash.n - 1);
  while (i32s_get(&F->lhash, j) >= 0) {
    struct lkey k = lkeys_get(&F->lkeys, i32s_get(&F->lhash, j));
    if (k.tag == key.tag && k.a == key.a && k.b == key.b && k.c == key.c)
      return i32s_get(&F->lhash, j);
    j = (j + 1) & (F->lhash.n - 1);
  }
  int32_t id = (int32_t)F->loans.n;
  int32_t root = make.place >= 0 && places_ref(&F->places, make.place)->has_deref
                     ? places_ref(&F->places, make.place)->root
                     : -1;
  loans_push(F->A, &F->loans, make);
  lkeys_push(F->A, &F->lkeys, key);
  ivec_push(F->A, &F->lroot, root);
  *i32s_at(&F->lhash, j) = id;
  return id;
}

lifetimes(r) static int32_t mk_loan(struct LT(fa, r) *F, int32_t site, lendle_loc loc,
                                    int32_t p, bool mut) {
  struct lkey k = {1, site, p, mut};
  struct loan l = {p, -1, -1, LT_NONE, loc, mut};
  if (places_ref(&F->places, p)->has_deref)
    *u8s_at(&F->deref_loans, places_ref(&F->places, p)->root) = 1;
  return loan_get(F, k, l);
}

lifetimes(r) static int32_t mk_param_loan(struct LT(fa, r) *F, int32_t var, lendle_id lt) {
  struct lkey k = {2, var, lt, 0};
  struct lendle_vars vars = F->vars;
  struct loan l = {-1, -1, var, lt, ir_var(vars, var)->loc, false};
  return loan_get(F, k, l);
}

lifetimes(r) static int32_t mk_region_loan(struct LT(fa, r) *F, int32_t site,
                                           int32_t region) {
  struct lkey k = {3, site, region, 0};
  struct lendle_nodes nodes = F->nodes;
  struct loan l = {-1, region, -1, LT_NONE, ir_node(nodes, site)->loc, false};
  struct lkey ks = {LK_RSUM, region, 0, 0}; // its region's summary (region_cap)
  loan_get(F, ks, l);
  return loan_get(F, k, l);
}

// A borrow from the region that is innermost where the function was
// called (a 'region' result when this function has opened none, and no
// arena argument says what it borrows): it outlives this function, but
// only as a 'region' borrow, so it can't be returned under another
// lifetime or kept in a 'static' place. It is a parameter-style loan
// (named lifetime 'region') that no variable of this function owns.
enum { BASE_REGION = 0x7ffffffe };
lifetimes(r) static int32_t mk_base_region_loan(struct LT(fa, r) *F, int32_t site) {
  struct lkey k = {4, site, 0, 0};
  struct lendle_nodes nodes = F->nodes;
  struct loan l = {-1, -1, BASE_REGION, F->T->s_region, ir_node(nodes, site)->loc, false};
  struct lkey ks = {LK_RSUM, -2, 0, 0}; // the summary (region_cap)
  loan_get(F, ks, l);
  return loan_get(F, k, l);
}

// A pointer read with va_arg: borrowed from the caller for this call,
// under no lifetime the function can name (h75). It is a parameter-style
// loan whose lifetime matches nothing, so it can't be kept in a 'static
// place, returned, or stored where the caller can see it.
enum { VA_LOAN = 0x7ffffffd, LT_VA = -0x7ffffff0 };
lifetimes(r) static int32_t mk_va_loan(struct LT(fa, r) *F, int32_t site) {
  struct lkey k = {5, site, 0, 0};
  struct lendle_nodes nodes = F->nodes;
  struct loan l = {-1, -1, VA_LOAN, LT_VA, ir_node(nodes, site)->loc, false};
  return loan_get(F, k, l);
}

// A call's owned result, which an out-parameter borrows from (ref(return)):
// a loan standing for "the result", until the result is stored somewhere
// (res_bind makes it a borrow of that place). Parameter-style, under
// 'return, which only this function's own ref(return) out-parameters have.
enum { RES_LOAN = 0x7ffffffc };
lifetimes(r) static int32_t mk_res_loan(struct LT(fa, r) *F, int32_t site, bool mut) {
  struct lkey k = {7, site, 0, mut};
  struct lendle_nodes nodes = F->nodes;
  struct loan l = {-1, -1, RES_LOAN, F->T->s_return, ir_node(nodes, site)->loc, mut};
  return loan_get(F, k, l);
}

lifetimes(r) static int32_t region_id_for(struct LT(fa, r) *F, int32_t site) {
  if (i32s_get(&F->region_of, site) < 0) {
    struct lendle_nodes nodes = F->nodes;
    *i32s_at(&F->region_of, site) = (int32_t)F->region_locs.n;
    ivec_push(F->A, &F->region_locs, (int32_t)ir_node(nodes, site)->loc);
  }
  return i32s_get(&F->region_of, site);
}

// ---------------------------------------------------------------------------
// State operations

// Where var's entry is in m, or where it would go.
lifetimes(r) slice_impl(vmap) static uint32_t vm_find(const struct LT(vmap, r) *m, int32_t var) {
  uint32_t lo = 0, hi = m->n;
  while (lo < hi) {
    uint32_t mid = lo + (hi - lo) / 2;
    if (m->v[mid].var < var)
      lo = mid + 1;
    else
      hi = mid;
  }
  return lo;
}

lifetimes(r) static const struct iset *ref(r) vm_get(const struct LT(vmap, r) *m,
                                                     int32_t var) {
  uint32_t lo = vm_find(m, var);
  return lo < m->n && vmap_ref(m, lo)->var == var ? vmap_ref(m, lo)->s : NULL;
}

// Index of var's entry, inserting an empty one if needed.
lifetimes(r) static uint32_t vm_slot(const struct arena *ref(r) A, struct LT(vmap, r) *m,
                                     int32_t var) {
  uint32_t lo = vm_find(m, var);
  if (lo < m->n && vmap_ref(m, lo)->var == var)
    return lo;
  struct LT(vent, r) e = {var, NULL};
  vmap_insert(A, m, lo, e);
  return lo;
}

lifetimes(r) static void vm_set(const struct arena *ref(r) A, struct LT(vmap, r) *m,
                                int32_t var, const struct iset *ref(r) s) {
  uint32_t i = vm_slot(A, m, var);
  vmap_at(m, i)->s = s;
}

lifetimes(r) static void vm_union(const struct arena *ref(r) A, struct LT(vmap, r) *m,
                                  int32_t var, const struct iset *ref(r) s) {
  uint32_t i = vm_slot(A, m, var);
  vmap_at(m, i)->s = iset_union(A, vmap_ref(m, i)->s, s);
}

lifetimes(r) static void vm_erase(struct LT(vmap, r) *m, int32_t var) {
  for (uint32_t i = 0; i < m->n; i++)
    if (vmap_ref(m, i)->var == var) {
      vmap_erase(m, i);
      return;
    }
}

lifetimes(r) static bool vm_eq(const struct LT(vmap, r) *a,
                               const struct LT(vmap, r) *b) {
  if (a->n != b->n)
    return false;
  for (uint32_t i = 0; i < a->n; i++)
    if (vmap_ref(a, i)->var != vmap_ref(b, i)->var ||
        !iset_eq(vmap_ref(a, i)->s, vmap_ref(b, i)->s))
      return false;
  return true;
}

// Drop entries whose set is empty.
lifetimes(r) static void vm_drop_empty(struct LT(vmap, r) *m) {
  uint32_t k = 0;
  for (uint32_t i = 0; i < m->n; i++)
    if (iset_size(vmap_ref(m, i)->s))
      *vmap_at(m, k++) = vmap_get(m, i);
  vmap_truncate(m, k);
}

// Variable d's loan set gets loans s: remember d as a holder of loans
// through other variables.
lifetimes(r) static void note_holders(struct LT(fa, r) *F, int32_t d, const struct iset *s) {
  const struct arena *A = F->A;
  for (uint32_t i = 0; i < iset_size(s); i++) {
    int32_t v = ivec_get(&F->lroot, iset_get(s, i));
    if (v < 0 || u8s_get(&F->holders_all, v))
      continue;
    bool seen = false;
    for (uint32_t k = 0; k < ivecs_ref(&F->holders, v)->n && !seen; k++)
      seen = ivec_get(ivecs_at(&F->holders, v), k) == d;
    if (seen)
      continue;
    if (ivecs_ref(&F->holders, v)->n >= 64)
      *u8s_at(&F->holders_all, v) = 1;
    else
      ivec_push(A, ivecs_at(&F->holders, v), d);
  }
}

// Loans of one region (opened here, or the caller's: BASE_REGION) differ
// only in where they were made, which only notes show. A set that would
// hold more than RCAP of one region's holds that region's summary loan
// instead (made with the region's first loan), which from then on stands for all
// of them: values shuffled round a loop don't drag every allocation site
// of the region along (p05: 750 structs rotated in a region loop went
// quadratic in states and loop passes). The summary absorbs the rest, so
// sets still only grow.
enum { RCAP = 4, RGROUPS = 16 };
// One region's loans in a set: its key (region_group), how many, whether
// the summary is among them, and the summary that stands for them (-1 if
// they stay).
struct rgroup {
  int32_t key;
  uint32_t cnt;
  bool sum;
  int32_t rep;
};
struct rgroups {
  struct rgroup v[RGROUPS];
  uint32_t n;
} slice(v, n);
slice_impl(rgroups) static struct rgroup *rgroups_at(struct rgroups *s, uint32_t i) {
  if (i >= s->n)
    slice_oob();
  return &s->v[i];
}
// The group with key g, or s->n if there is none.
slice_impl(rgroups) static uint32_t rgroups_find(const struct rgroups *s, int32_t g) {
  uint32_t j = 0;
  while (j < s->n && s->v[j].key != g)
    j++;
  return j;
}
slice_impl(rgroups) static void rgroups_push(struct rgroups *s, struct rgroup x) {
  if (s->n >= RGROUPS)
    slice_oob();
  s->v[s->n++] = x;
}
lifetimes(r) static int32_t region_group(const struct LT(fa, r) *F, int32_t l) {
  const struct loan *L = loans_ref(&F->loans, l);
  return L->region >= 0 ? L->region : L->param == BASE_REGION ? -2 : -1;
}
lifetimes(r) static const struct iset *ref(r) region_cap(const struct LT(fa, r) *F,
                                                         const struct iset *ref(r) ls) {
  uint32_t n = iset_size(ls);
  if (n <= 1)
    return ls;
  struct rgroups G = {0};
  bool any = false;
  for (uint32_t i = 0; i < n; i++) {
    int32_t g = region_group(F, iset_get(ls, i));
    if (g == -1)
      continue;
    uint32_t j = rgroups_find(&G, g);
    if (j == G.n) {
      if (G.n == RGROUPS)
        continue;
      struct rgroup ng = {g, 0, false, -1};
      rgroups_push(&G, ng);
    }
    struct rgroup *gr = rgroups_at(&G, j);
    gr->cnt++;
    if (lkeys_ref(&F->lkeys, iset_get(ls, i))->tag == LK_RSUM)
      gr->sum = true;
    if (gr->sum ? gr->cnt > 1 : gr->cnt > RCAP)
      any = true;
  }
  if (!any)
    return ls;
  for (uint32_t j = 0; j < G.n; j++) {
    struct rgroup *gr = rgroups_at(&G, j);
    gr->rep = -1;
    if (gr->sum ? gr->cnt > 1 : gr->cnt > RCAP) {
      struct lkey k = {LK_RSUM, gr->key, 0, 0};
      gr->rep = loan_find(F, k); // made with the region's first loan
    }
  }
  const struct iset *out = NULL;
  for (uint32_t i = 0; i < n; i++) {
    int32_t g = region_group(F, iset_get(ls, i));
    uint32_t j = g != -1 ? rgroups_find(&G, g) : G.n;
    if (j < G.n && rgroups_at(&G, j)->rep >= 0 && iset_get(ls, i) != rgroups_at(&G, j)->rep)
      continue;
    out = iset_add(F->A, out, iset_get(ls, i));
  }
  for (uint32_t j = 0; j < G.n; j++)
    if (rgroups_at(&G, j)->rep >= 0)
      out = iset_add(F->A, out, rgroups_at(&G, j)->rep);
  return out;
}

// Loan L is in set S, itself or through its region's summary.
lifetimes(r) static bool loan_covered(const struct LT(fa, r) *F, const struct iset *ls, int32_t l) {
  if (iset_has(ls, l))
    return true;
  int32_t g = region_group(F, l);
  if (g == -1)
    return false;
  struct lkey k = {LK_RSUM, g, 0, 0};
  int32_t sum = loan_find(F, k);
  return sum >= 0 && iset_has(ls, sum);
}

// vm_set / vm_union on a loan map (outer, inner).
lifetimes(r) static void lset(struct LT(fa, r) *F, struct LT(vmap, r) *m, int32_t var,
                              const struct iset *ref(r) s) {
  s = region_cap(F, s);
  note_holders(F, var, s);
  vm_set(F->A, m, var, s);
}
lifetimes(r) static void lunion(struct LT(fa, r) *F, struct LT(vmap, r) *m, int32_t var,
                                const struct iset *ref(r) s) {
  note_holders(F, var, s);
  vm_union(F->A, m, var, s);
  const struct iset *u = vm_get(m, var);
  const struct iset *c = region_cap(F, u);
  if (c != u)
    vm_set(F->A, m, var, c);
}

// Where x is in the sorted v, or where it would go.
slice_impl(ivec) static uint32_t ivec_find(const struct LT(ivec, _) *v, int32_t x) {
  uint32_t lo = 0, hi = v->n;
  while (lo < hi) {
    uint32_t mid = lo + (hi - lo) / 2;
    if (v->v[mid] < x)
      lo = mid + 1;
    else
      hi = mid;
  }
  return lo;
}

static bool ivec_has_sorted(const struct LT(ivec, _) *v, int32_t x) {
  uint32_t lo = ivec_find(v, x);
  return lo < v->n && ivec_get(v, lo) == x;
}

lifetimes(r) static bool ivec_insert_sorted(const struct arena *ref(r) A,
                                            struct LT(ivec, r) *v, int32_t x) {
  uint32_t lo = ivec_find(v, x);
  if (lo < v->n && ivec_get(v, lo) == x)
    return false;
  ivec_insert(A, v, lo, x);
  return true;
}

lifetimes(r) static void ivec_erase_sorted(struct LT(ivec, r) *v, int32_t x) {
  for (uint32_t i = 0; i < v->n; i++)
    if (ivec_get(v, i) == x) {
      ivec_erase(v, i);
      return;
    }
}

slice_impl(ivec) static bool ivec_eq(const struct LT(ivec, _) *a, const struct LT(ivec, _) *b) {
  return a->n == b->n && (a->n == 0 || memcmp(a->v, b->v, a->n * sizeof(int32_t)) == 0);
}

// Index of the entry for ord, or where it would go (*found = false).
lifetimes(r) slice_impl(ownvec) static uint32_t own_find(const struct LT(ownvec, r) *o,
                                                          int32_t ord, bool *found) {
  uint32_t lo = 0, hi = o->n;
  while (lo < hi) {
    uint32_t mid = lo + (hi - lo) / 2;
    if (o->v[mid].ord < ord)
      lo = mid + 1;
    else
      hi = mid;
  }
  *found = lo < o->n && ownvec_ref(o, lo)->ord == ord;
  return lo;
}

lifetimes(r) static void own_erase_at(struct LT(ownvec, r) *o, uint32_t i) {
  ownvec_erase(o, i);
}

// What variable v points to is no longer known to be fresh or zeroed.
lifetimes(r) static void mem_forget(struct LT(state, r) *S, int32_t v) {
  ivec_erase_sorted(&S->fresh, v);
  ivec_erase_sorted(&S->zeroed, v);
}

lifetimes(r) static void state_copy(const struct arena *ref(r) A, struct LT(state, r) *d,
                                    const struct LT(state, r) *s) {
  d->reached = s->reached;
  ownvec_copy(A, &d->owned, &s->owned);
  ivec_copy(A, &d->fresh, &s->fresh);
  ivec_copy(A, &d->zeroed, &s->zeroed);
  vmap_copy(A, &d->outer, &s->outer);
  vmap_copy(A, &d->inner, &s->inner);
  vmap_copy(A, &d->marks, &s->marks);
  vmap_copy(A, &d->alias, &s->alias);
  vmap_copy(A, &d->same, &s->same);
  vmap_copy(A, &d->status, &s->status);
  vmap_copy(A, &d->okv, &s->okv);
  vmap_copy(A, &d->stl, &s->stl);
  ivec_copy(A, &d->regions, &s->regions);
}

lifetimes(r) static void state_clear(struct LT(state, r) *s) {
  s->reached = false;
  ownvec_clear(&s->owned);
  ivec_clear(&s->fresh);
  ivec_clear(&s->zeroed);
  ivec_clear(&s->regions);
  vmap_clear(&s->outer);
  vmap_clear(&s->inner);
  vmap_clear(&s->marks);
  vmap_clear(&s->alias);
  vmap_clear(&s->same);
  vmap_clear(&s->status);
  vmap_clear(&s->okv);
  vmap_clear(&s->stl);
}

// (one lifetime for both: each gets what the other borrowed)
lifetimes(r) static void state_swap(struct LT(state, r) *a, struct LT(state, r) *b) {
  struct LT(state, r) t = *a;
  *a = *b;
  *b = t;
}

// Equal, ignoring the move/free locations.
lifetimes(r) static bool state_eq(const struct LT(state, r) *a,
                                  const struct LT(state, r) *b) {
  if (a->reached != b->reached || !ivec_eq(&a->fresh, &b->fresh) ||
      !ivec_eq(&a->zeroed, &b->zeroed) ||
      !vm_eq(&a->outer, &b->outer) || !vm_eq(&a->inner, &b->inner) ||
      !vm_eq(&a->marks, &b->marks) || !vm_eq(&a->alias, &b->alias) ||
      !vm_eq(&a->same, &b->same) || !vm_eq(&a->status, &b->status) ||
      !vm_eq(&a->okv, &b->okv) || !vm_eq(&a->stl, &b->stl) ||
      !ivec_eq(&a->regions, &b->regions) ||
      a->owned.n != b->owned.n)
    return false;
  for (uint32_t i = 0; i < a->owned.n; i++)
    if (ownvec_ref(&a->owned, i)->ord != ownvec_ref(&b->owned, i)->ord ||
        ownvec_ref(&a->owned, i)->bits != ownvec_ref(&b->owned, i)->bits ||
        ownvec_ref(&a->owned, i)->ver != ownvec_ref(&b->owned, i)->ver ||
        ownvec_ref(&a->owned, i)->okb != ownvec_ref(&b->owned, i)->okb ||
        ownvec_ref(&a->owned, i)->errb != ownvec_ref(&b->owned, i)->errb)
      return false;
  return true;
}

struct owninfo {
  uint8_t bits;
  lendle_loc where;
  uint8_t ver; // a status-correlated effect's call site (see ownent)
};

// Projections k.. of P are all field steps.
lifetimes(r) static bool fields_only(const struct LT(fa, r) *F, int32_t p, uint32_t k) {
  // (the element of a one-element array is as good as a field: it is the
  // only one; see struct place, loose)
  for (int32_t q = p; places_ref(&F->places, q)->depth > k; q = places_ref(&F->places, q)->parent)
    if (places_ref(&F->places, q)->pk != PK_FIELD &&
        !(places_ref(&F->places, q)->pk == PK_INDEX && !places_ref(&F->places, q)->many))
      return false;
  return true;
}

// Alias sets hold places, or ALIAS_UNKNOWN (it may point somewhere
// else), or ALIAS_NULL (a field or element known to point nowhere: NULL,
// or not set yet; ignored when read).
enum { ALIAS_DEPTH = 6, ALIAS_MAX = 8, ALIAS_NULL = 0x7ffffffe, ALIAS_UNKNOWN = 0x7fffffff };
lifetimes(r) static const struct iset *ref(r) aliases(struct LT(fa, r) *F,
                                                      const struct LT(state, r) *S, int32_t p);

// P, or what it names through exact aliases (prev = cur = &c: prev->host
// is c.host; pp = &p: *pp is p; ppp = &pp: **ppp is p). The ownership
// state of a place reached through exact local aliases is kept on this
// one place, so a move or free through one spelling is seen through all
// (h60). Loans and accesses keep the place as written: an access through
// cur is made through cur's own loan of c.
lifetimes(r) static int32_t canon(struct LT(fa, r) *F, const struct LT(state, r) *S, int32_t p) {
  for (int k = 0; S && p >= 0 && k < 8; k++) {
    const struct iset *as = aliases(F, S, p);
    if (iset_size(as) != 1 || iset_get(as, 0) == ALIAS_UNKNOWN || iset_get(as, 0) == p)
      break;
    p = iset_get(as, 0);
  }
  return p;
}

// Ownership state of P (defaults if the state says nothing).
lifetimes(r) static struct owninfo lookup_own1(struct LT(fa, r) *F,
                                               const struct LT(state, r) *S, int32_t p);
lifetimes(r) static void via_changed(struct LT(fa, r) *F, struct LT(state, r) *S, int32_t k);
lifetimes(r) static struct owninfo lookup_own(struct LT(fa, r) *F,
                                              const struct LT(state, r) *S, int32_t p) {
  return lookup_own1(F, S, canon(F, S, p));
}

// ...of P itself, as written.
lifetimes(r) static struct owninfo lookup_own1(struct LT(fa, r) *F,
                                               const struct LT(state, r) *S, int32_t p) {
  struct owninfo o = {0, 0, 0};
  if (places_ref(&F->places, p)->rawd) {
    o.bits = INIT; // (through a raw pointer: whatever unsafe code says)
    return o;
  }
  int32_t ord = place_ord(F, p);
  bool found;
  uint32_t i = own_find(&S->owned, ord, &found);
  if (found) {
    o.bits = ownvec_ref(&S->owned, i)->bits;
    o.where = ownvec_ref(&S->owned, i)->where;
    o.ver = ownvec_ref(&S->owned, i)->ver;
    return o;
  }
  uint32_t n = p_depth(F, p);
  struct lendle_vars vars = F->vars;
  int32_t root = p_root(F, p);
  if (fields_only(F, p, 0) && ir_var(vars, root)->local && !is_param(F, root))
    o.bits = UNINIT; // a local whose declaration hasn't run (a goto jumped over it)
  else if (n == 0)
    o.bits = UNKNOWN;
  else if (n >= 2 && p_proj(F, p, 0) == PK_DEREF && fields_only(F, p, 1) &&
           ivec_has_sorted(&S->fresh, p_root(F, p)))
    o.bits = UNINIT; // a field (or a nested member's field) of fresh malloc'd memory
  else if (n == 1 && is_param(F, p_root(F, p)))
    o.bits = UNKNOWN; // *out of a T *own *out parameter: may hold a value or not
  else if (p_has_deref(F, p))
    o.bits = INIT;
  else
    o.bits = UNKNOWN;
  return o;
}

lifetimes(r) static void set_own1(struct LT(fa, r) *F, struct LT(state, r) *S,
                                  int32_t p, uint8_t bits, lendle_loc where) {
  if (places_ref(&F->places, p)->rawd)
    return; // (through a raw pointer: not tracked)
  if (places_ref(&F->places, p)->loose) {
    // One place for many owners (docs/core.md, "Elements of many"): a
    // weak update. A release (a move or free of some element) adds to
    // what they may be, and marks the summary RELEASED for good; a store
    // (some element set) refills the element released last, whichever
    // index it was: lendle can't tell indexes apart.
    struct owninfo o = lookup_own1(F, S, p);
    if (bits & (MOVED | FREED)) {
      bits = (uint8_t)(o.bits | bits | RELEASED);
    } else {
      bits = (uint8_t)((o.bits & ~(MOVED | FREED | UNINIT)) | bits);
      if (!(o.bits & (MOVED | FREED)))
        where = o.where;
    }
  }
  int32_t ord = place_ord(F, p);
  bool found;
  uint32_t i = own_find(&S->owned, ord, &found);
  if (!found) {
    struct ownent z = {0};
    z.ord = ord;
    ownvec_insert(F->A, &S->owned, i, z);
  }
  ownvec_at(&S->owned, i)->bits = bits;
  ownvec_at(&S->owned, i)->where = where;
  ownvec_at(&S->owned, i)->ver = ownvec_at(&S->owned, i)->okb = ownvec_at(&S->owned, i)->errb = 0;
  ownvec_at(&S->owned, i)->via = -1;
}

// The state is set on the canonical place, and on P as written too: when
// the alias stops being exact (a join of two targets), the spelling is
// all that is left to go by.
lifetimes(r) static void set_own(struct LT(fa, r) *F, struct LT(state, r) *S,
                                 int32_t p, uint8_t bits, lendle_loc where) {
  int32_t q = canon(F, S, p);
  set_own1(F, S, q, bits, where);
  if (q != p)
    set_own1(F, S, p, bits, where);
}

// Owned place P (as written, or what it names) is an element of many:
// its state is a summary (set_own1), so nothing about one element can be
// told from it.
lifetimes(r) static bool loose_at(struct LT(fa, r) *F, const struct LT(state, r) *S, int32_t p) {
  return places_ref(&F->places, p)->loose || places_ref(&F->places, canon(F, S, p))->loose;
}

// What a summary of many owners (bits) must not be when they go away
// (freed with what holds them, or out of scope): set, and none of them
// ever released on any path. Each may still leak; this is the case where
// every one does.
static bool none_released(uint8_t bits, uint8_t set) {
  return (bits & set) && !(bits & (MOVED | FREED | RELEASED));
}

// Forget what is known about the pointers stored below P (the alias
// entries of fields and elements under it): P's contents changed.
lifetimes(r) static void alias_forget_below(struct LT(fa, r) *F, struct LT(state, r) *S,
                                            int32_t p) {
  if (!places_ref(&F->places, p)->has_child || !S->alias.n ||
      vmap_ref(&S->alias, S->alias.n - 1)->var < (int32_t)F->fn->vars.n)
    return;
  uint32_t k = 0, dp = p_depth(F, p);
  for (uint32_t i = 0; i < S->alias.n; i++) {
    int32_t q = vmap_ref(&S->alias, i)->var;
    if (q >= (int32_t)F->fn->vars.n && p_depth(F, q) > dp && is_prefix(F, p, q))
      continue;
    *vmap_at(&S->alias, k++) = vmap_get(&S->alias, i);
  }
  vmap_truncate(&S->alias, k);
}

// Forget the ownership states of places below P (and the pointers kept
// there).
lifetimes(r) static void erase_sub1(struct LT(fa, r) *F, struct LT(state, r) *S,
                                    int32_t p) {
  // (below an element of many is what every element holds: one element
  // changing leaves the others' as they were)
  if (!places_ref(&F->places, p)->has_child || places_ref(&F->places, p)->loose)
    return;
  alias_forget_below(F, S, p);
  uint32_t k = 0, dp = p_depth(F, p);
  for (uint32_t i = 0; i < S->owned.n; i++) {
    int32_t q = ord_place(F, ownvec_ref(&S->owned, i)->ord);
    if (p_depth(F, q) > dp && is_prefix(F, p, q))
      continue;
    *ownvec_at(&S->owned, k++) = ownvec_get(&S->owned, i);
  }
  ownvec_truncate(&S->owned, k);
}

lifetimes(r) static void erase_sub(struct LT(fa, r) *F, struct LT(state, r) *S,
                                   int32_t p) {
  int32_t q = canon(F, S, p);
  erase_sub1(F, S, q);
  if (q != p)
    erase_sub1(F, S, p);
}

// Whether a struct held by value has owned pointer fields, directly or
// in struct members (not through pointers).
lifetimes(r) static bool rec_has_own(struct LT(fa, r) *F, lendle_id rec, uint32_t depth) {
  if (rec < 0 || depth > FIELD_DEPTH)
    return false;
  if (u8s_get(&F->rec_owns, rec))
    return u8s_get(&F->rec_owns, rec) == 2;
  const struct lendle_record *R = ir_record(F->tu->records, rec);
  bool r = false;
  if (R->has_def && !R->is_union)
    for (uint32_t i = 0; i < R->fields.n && !r; i++) {
      lendle_id ft = ir_field(F->tu->fields, ir_id(R->fields, i))->type;
      struct ann fa = type_ann(F, ft);
      // (a one-element array field is its element: struct place, loose)
      bool one = fa.is_array && ft >= 0 && ir_type(F->tu->types, ft)->count == 1;
      if (ann_own(&fa) && (!fa.is_array || one))
        r = true;
      else if (!fa.is_ptr && (!fa.is_array || one) && fa.rec >= 0)
        r = rec_has_own(F, fa.rec, depth + 1);
    }
  *u8s_at(&F->rec_owns, rec) = r ? 2 : 1;
  return r;
}

// A struct value (not a pointer to one) with owned fields.
lifetimes(r) static bool struct_owns(struct LT(fa, r) *F, const struct ann *a) {
  return !a->is_ptr && !a->is_array && a->rec >= 0 && rec_has_own(F, a->rec, 0);
}

// The place the walks over a struct's owned fields track for field F of
// struct storage SP, with its annotation in *FA: the field, or the one
// element of a one-element array field (struct place, loose); -1 for an
// array of more than one, whose elements aren't tracked.
lifetimes(r) static int32_t
    field_place(struct LT(fa, r) * F, int32_t sp, int32_t f, struct ann *fa) {
  lendle_id ft = ir_field(F->tu->fields, f)->type;
  *fa = type_ann(F, ft);
  int32_t fp = p_field(F, sp, f);
  if (!fa->is_array || fa->is_ptr)
    return fp;
  if (ft < 0 || ir_type(F->tu->types, ft)->count != 1)
    return -1;
  int32_t ep = p_index(F, fp);
  *fa = type_ann(F, places_ref(&F->places, ep)->type);
  return ep;
}

// Whether a record reaches a 'region borrow field: directly, in a struct
// member, or through a pointer (owned or borrowed) to another struct.
// Region memory read out of a parameter's struct belongs to the function's
// implicit 'region (README, "Regions").
lifetimes(r) static bool type_reaches_region(struct LT(fa, r) *F, lendle_id type, uint32_t depth);
lifetimes(r) static bool rec_dfs_region(struct LT(fa, r) *F, lendle_id rec) {
  if (rec < 0 || u32s_get(&F->rec_stamp, rec) == F->rstamp)
    return false;
  *u32s_at(&F->rec_stamp, rec) = F->rstamp;
  if (u8s_get(&F->rec_region, rec))
    return u8s_get(&F->rec_region, rec) == 2;
  const struct lendle_record *R = ir_record(F->tu->records, rec);
  if (!R->has_def)
    return false;
  for (uint32_t i = 0; i < R->fields.n; i++) {
    lendle_id ft = ir_field(F->tu->fields, ir_id(R->fields, i))->type;
    struct ann fa = type_ann(F, ft);
    if (ann_borrow(&fa) && fa.lt == F->T->s_region)
      return true;
    if (type_reaches_region(F, ft, 0))
      return true;
  }
  return false;
}

lifetimes(r) static bool type_reaches_region(struct LT(fa, r) *F, lendle_id type, uint32_t depth) {
  while (type >= 0 && depth++ < 8) {
    const struct lendle_type *t = ir_type(F->tu->types, type);
    if (t->fn_ptr)
      return false;
    if (t->rec >= 0)
      return rec_dfs_region(F, t->rec);
    type = t->pointee;
  }
  return false;
}

lifetimes(r) static bool rec_reaches_region(struct LT(fa, r) *F, lendle_id rec) {
  if (rec < 0)
    return false;
  if (!u8s_get(&F->rec_region, rec)) {
    F->rstamp++;
    *u8s_at(&F->rec_region, rec) = rec_dfs_region(F, rec) ? 2 : 1;
  }
  return u8s_get(&F->rec_region, rec) == 2;
}

// A value of this type (a struct, or a pointer to one) reaches region
// memory the caller handed in.
lifetimes(r) static bool reaches_region(struct LT(fa, r) *F, const struct ann *a) {
  return !a->fn_ptr && rec_reaches_region(F, a->rec);
}

// Set every owned field of struct storage P (nested members included).
// Whether owned place P is moved out or freed on some path.
lifetimes(r) static bool own_dead(struct LT(fa, r) *F, const struct LT(state, r) *S, int32_t p) {
  p = canon(F, S, p);
  bool found;
  uint32_t i = own_find(&S->owned, place_ord(F, p), &found);
  return found && (ownvec_ref(&S->owned, i)->bits & (MOVED | FREED));
}

// erase_sub, but owned places that are moved out or freed stay that way:
// lending a struct with a dead field is an error (BorrowPartial), and the
// callee isn't taken to have repaired it.
lifetimes(r) static void erase_live1(struct LT(fa, r) *F, struct LT(state, r) *S, int32_t p) {
  if (!places_ref(&F->places, p)->has_child || places_ref(&F->places, p)->loose)
    return;
  alias_forget_below(F, S, p);
  uint32_t k = 0, dp = p_depth(F, p);
  for (uint32_t i = 0; i < S->owned.n; i++) {
    int32_t q = ord_place(F, ownvec_ref(&S->owned, i)->ord);
    if (p_depth(F, q) > dp && is_prefix(F, p, q) &&
        !(ownvec_ref(&S->owned, i)->bits & (MOVED | FREED)))
      continue;
    *ownvec_at(&S->owned, k++) = ownvec_get(&S->owned, i);
  }
  ownvec_truncate(&S->owned, k);
}

lifetimes(r) static void erase_live(struct LT(fa, r) *F, struct LT(state, r) *S, int32_t p) {
  int32_t q = canon(F, S, p);
  erase_live1(F, S, q);
  if (q != p)
    erase_live1(F, S, p);
}

// Place P's value may change: borrows known to equal it (or a place
// under it) no longer do.
lifetimes(r) static void same_forget(struct LT(fa, r) *F, struct LT(state, r) *S, int32_t p) {
  for (uint32_t i = S->same.n; i-- > 0;) {
    const struct iset *t = vmap_ref(&S->same, i)->s;
    if (iset_size(t) && is_prefix(F, p, iset_get(t, 0)))
      vm_erase(&S->same, vmap_ref(&S->same, i)->var);
  }
}

lifetimes(r) static void set_fields(struct LT(fa, r) *F, struct LT(state, r) *S,
                                    int32_t p, lendle_id rec, uint8_t bits, lendle_loc loc,
                                    uint32_t depth, bool keep_dead) {
  const struct lendle_record *R = ir_record(F->tu->records, rec);
  if (!R->has_def || R->is_union || depth > FIELD_DEPTH)
    return;
  for (uint32_t i = 0; i < R->fields.n; i++) {
    struct ann fa;
    int32_t fp = field_place(F, p, ir_id(R->fields, i), &fa);
    if (fp < 0)
      continue;
    if (ann_own(&fa) && !fa.is_array) {
      if (keep_dead && own_dead(F, S, fp))
        continue;
      erase_sub(F, S, fp);
      set_own(F, S, fp, bits, loc);
    } else if (struct_owns(F, &fa))
      set_fields(F, S, fp, fa.rec, bits, loc, depth + 1, keep_dead);
  }
}

// The callee may have replaced them, but the owned fields of struct
// storage P are still valid and owned (it can't leave them freed).
// keep_dead: fields already moved out or freed stay so (see erase_live).
lifetimes(r) static void own_fields_init(struct LT(fa, r) *F, struct LT(state, r) *S, int32_t p,
                                         lendle_loc loc, bool keep_dead) {
  struct ann a = place_ann(F, p);
  if (struct_owns(F, &a))
    set_fields(F, S, p, a.rec, INIT, loc, 0, keep_dead);
}

lifetimes(r) static const struct iset *ref(r) alias_cap(const struct LT(fa, r) *F,
                                                        const struct iset *ref(r) ts, int32_t self);
lifetimes(r) static bool moved_through(struct LT(fa, r) *F, const struct LT(state, r) *S,
                                       int32_t op);

// The first owned field of struct storage SP (record REC, nested structs
// held by value included) whose state has one of `bits`, or -1.
lifetimes(r) static int32_t field_with(struct LT(fa, r) *F, const struct LT(state, r) *S,
                                       int32_t sp, lendle_id rec, uint8_t bits, uint32_t depth) {
  const struct lendle_record *R = ir_record(F->tu->records, rec);
  if (!R->has_def || R->is_union || depth > FIELD_DEPTH)
    return -1;
  for (uint32_t i = 0; i < R->fields.n; i++) {
    struct ann fa;
    int32_t fp = field_place(F, sp, ir_id(R->fields, i), &fa);
    if (fp < 0)
      continue;
    if (ann_own(&fa) && !fa.is_array) {
      uint8_t ob = lookup_own(F, S, fp).bits;
      // (an element of many: only what holds for every one of them, see
      // none_released; moved out or freed is a put-back duty)
      if (loose_at(F, S, fp)
              ? (ob & bits & (MOVED | FREED | NUL)) ||
                    ((bits & (INIT | UNKNOWN)) && none_released(ob, bits & (INIT | UNKNOWN)))
              : (ob & bits))
        return fp;
    } else if (struct_owns(F, &fa)) {
      int32_t r = field_with(F, S, fp, fa.rec, bits, depth + 1);
      if (r >= 0)
        return r;
    }
  }
  return -1;
}

lifetimes(r) static bool join_rec_fields(struct LT(fa, r) *F, struct LT(state, r) *into,
                                         const struct LT(state, r) *from, int32_t sp,
                                         lendle_id rec, uint32_t depth) {
  const struct lendle_record *R = ir_record(F->tu->records, rec);
  if (!R->has_def || R->is_union || depth > FIELD_DEPTH)
    return false;
  bool changed = false;
  for (uint32_t i = 0; i < R->fields.n; i++) {
    struct ann fa;
    int32_t fp = field_place(F, sp, ir_id(R->fields, i), &fa);
    if (fp < 0)
      continue;
    if (ann_own(&fa) && !fa.is_array) {
      struct owninfo a = lookup_own(F, into, fp), b = lookup_own(F, from, fp);
      uint8_t nb = a.bits | b.bits;
      if (nb != a.bits)
        changed = true;
      set_own(F, into, fp, nb, a.where ? a.where : b.where);
    } else if (!fa.is_ptr && !fa.is_array && fa.rec >= 0 && rec_has_own(F, fa.rec, 0)) {
      changed |= join_rec_fields(F, into, from, fp, fa.rec, depth + 1);
    }
  }
  return changed;
}

lifetimes(r) static bool join_fresh_fields(struct LT(fa, r) *F, struct LT(state, r) *into,
                                           const struct LT(state, r) *from, int32_t v) {
  struct ann a = var_ann(F, v);
  if (!a.is_ptr || a.is_array || a.rec < 0)
    return false;
  return join_rec_fields(F, into, from, p_deref(F, v), a.rec, 0);
}

// A status a branch has decided: what call site SITE's test said (the
// status map keeps it, negated, in place of the site), so that a chain
// `rc = f(&b); if (!rc) rc = g(&b); if (rc) goto fail;` still knows at
// the last test what failing means for b.
// A status variable holding a constant (`CURLcode result = CURLE_OK;`)
// is kept as konst(k), below the decided ones, for small k.
#define KONST_BASE (-1024)
#define KONST_MAX (1 << 20)
static int32_t decided(int32_t site, uint8_t out) { return -(site * 2 + (out == OUT_OK)); }
static bool is_decided(int32_t x) { return x < 0 && x > KONST_BASE; }
static int32_t decided_site(int32_t d) { return -d / 2; }
static uint8_t decided_out(int32_t d) { return ((-d) & 1) ? OUT_OK : OUT_ERR; }
static int32_t konst(int64_t k) { return KONST_BASE - (int32_t)k; }
static bool is_konst(int32_t x) { return x <= KONST_BASE; }
static int64_t konst_val(int32_t x) { return KONST_BASE - x; }
lifetimes(r) static uint8_t site_outcome(const struct LT(fa, r) *F, int32_t site, int64_t k);

// Node E is an integer constant (through casts): its value.
lifetimes(r) static bool const_of(const struct LT(fa, r) *F, int32_t e, int64_t *k) {
  while (e >= 0 &&
         (ir_node(F->nodes, e)->kind == LENDLE_N_ICAST ||
          ir_node(F->nodes, e)->kind == LENDLE_N_FULL) &&
         !(ir_node(F->nodes, e)->flags & LENDLE_F_ICONST))
    e = ir_node(F->nodes, e)->a;
  if (e < 0 || !(ir_node(F->nodes, e)->flags & LENDLE_F_ICONST))
    return false;
  *k = ir_node(F->nodes, e)->ival;
  return true;
}

// What a status value X that is not a pending site says under site
// SITE's test, if anything.
lifetimes(r) static uint8_t settled_out(const struct LT(fa, r) *F, int32_t x, int32_t site);

// The contract whose test decides call site SITE: the callee's, or this
// function's own for its pseudo site.
lifetimes(r) static const struct LT(sig, r) *ref(r)
    site_sig(const struct LT(fa, r) *F, int32_t site) {
  if ((uint32_t)site == F->self_site)
    return F->self;
  return sigs_ref(F->sigs, ir_node(F->nodes, i32s_get(&F->site_node, site))->sig);
}

lifetimes(r) static bool same_pred(const struct LT(fa, r) *F, int32_t s1, int32_t s2) {
  const struct LT(sig, r) *a = site_sig(F, s1);
  const struct LT(sig, r) *b = site_sig(F, s2);
  return a->ok_rel == b->ok_rel && a->ok_k == b->ok_k;
}

// Bits of a side where the status's outcome is OUT (or either, 0).
static void fold_out(struct ownent *e, uint8_t out, uint8_t bits) {
  if (out != OUT_ERR)
    e->okb |= bits;
  if (out != OUT_OK)
    e->errb |= bits;
}

lifetimes(r) static uint8_t settled_out(const struct LT(fa, r) *F, int32_t x, int32_t site) {
  if (is_decided(x))
    return same_pred(F, decided_site(x), site) ? decided_out(x) : OUT_UNKNOWN;
  if (is_konst(x))
    return site_outcome(F, site, konst_val(x));
  return OUT_UNKNOWN;
}

// The one status variable VAR holds in S for join_into (0: none, or more
// than one): its status, or, for a local that holds none but a constant
// whose outcome returned is known (okv), that outcome decided under the
// function's own pseudo site.
lifetimes(r) static int32_t join_status(const struct LT(fa, r) *F, const struct LT(state, r) *S,
                                        int32_t var) {
  const struct iset *s = vm_get(&S->status, var);
  if (s)
    return iset_size(s) == 1 ? iset_get(s, 0) : 0;
  const struct iset *o = vm_get(&S->okv, var);
  if (!F->self_site || iset_size(o) != 1 || (iset_get(o, 0) != OUT_OK && iset_get(o, 0) != OUT_ERR))
    return 0;
  return decided((int32_t)F->self_site, (uint8_t)iset_get(o, 0));
}

// Join `from` into `into`; whether `into` changed (ignoring move/free
// locations). A place on one side only is joined with the other side's
// default for it.
// Join map m of a state (0 outer, 1 inner, 2 marks, 3 alias) from src
// into dst; whether it changed.
lifetimes(r) static bool join_map(struct LT(fa, r) *F, struct LT(vmap, r) *dst,
                                  const struct LT(vmap, r) *src, int m) {
  bool changed = false;
  for (uint32_t i = 0; i < src->n; i++) {
    if (!iset_size(vmap_ref(src, i)->s))
      continue;
    uint32_t j = vm_slot(F->A, dst, vmap_ref(src, i)->var);
    const struct iset *old = vmap_ref(dst, j)->s;
    const struct iset *u = iset_union(F->A, old, vmap_ref(src, i)->s);
    // a field's or element's pointer not known on the other side may
    // point anywhere there
    if (m == 3 && !old && vmap_ref(src, i)->var >= (int32_t)F->fn->vars.n)
      u = iset_add(F->A, u, ALIAS_UNKNOWN);
    if (m == 3)
      u = alias_cap(F, u, -1);
    else if (m < 2)
      u = region_cap(F, u);
    if (iset_size(u) != iset_size(old))
      changed = true;
    vmap_at(dst, j)->s = u;
  }
  return changed;
}

// (Each status variable is joined so, up to JMAX of them: see join_into.)
enum { JMAX = 4 };
struct sjoin {
  int32_t var, m, x, y, st;
  uint8_t xo, yo;
  bool repend;
};
struct sjoins {
  struct sjoin v[JMAX];
  uint32_t n;
} slice(v, n);
slice_impl(sjoins) static const struct sjoin *sjoins_ref(const struct sjoins *s, uint32_t i) {
  if (i >= s->n)
    slice_oob();
  return &s->v[i];
}
slice_impl(sjoins) static void sjoins_push(struct sjoins *s, struct sjoin x) {
  if (s->n >= JMAX)
    slice_oob();
  s->v[s->n++] = x;
}
lifetimes(r) static bool join_into(struct LT(fa, r) *F, struct LT(state, r) *into,
                                   const struct LT(state, r) *from) {
  if (!from->reached)
    return false;
  if (!into->reached) {
    state_copy(F->A, into, from);
    return true;
  }
  bool changed = false;
  // One status variable whose two sides can be told apart by one test,
  // though they differ: two call sites with the same test (both join as
  // site jm), or a pending site on one side and a decided outcome or a
  // constant on the other (the side that can only come out one way counts
  // its places as that outcome's). Tags at jx (into) and jy (from) become
  // jm; an untagged side's bits join the outcomes it can have (jxo, jyo:
  // OK, ERR, or 0 for either).
  // Two outcomes already decided under the same test, opposite ones
  // (or a decided one and a constant), make the test pending again
  // (repend): each side's bits are that outcome's. The same outcome twice
  // stays decided (jst).
  // (Each status variable is joined so, up to JMAX of them: two statuses
  // carried round a loop, f16.)
  struct sjoins J = {0};
  // (a status local without a call's status, holding a constant that
  // says how returning it would come out, counts as decided under this
  // function's own test: join_status)
  for (uint32_t i = 0; i < into->status.n + into->okv.n && J.n < JMAX; i++) {
    bool st = i < into->status.n;
    int32_t var =
        st ? vmap_ref(&into->status, i)->var : vmap_ref(&into->okv, i - into->status.n)->var;
    if (!st && vm_get(&into->status, var))
      continue;
    int32_t x = join_status(F, into, var), y = join_status(F, from, var);
    if (x == y || x == 0 || y == 0)
      continue;
    int32_t jm = 0, jx = 0, jy = 0, jst = 0;
    uint8_t jxo = 0, jyo = 0;
    bool repend = false;
    if (x > 0 && y > 0) {
      if (!same_pred(F, x, y))
        continue;
      jm = x < y ? x : y;
      jx = x;
      jy = y;
    } else if (x > 0) {
      if (!(jyo = settled_out(F, y, x)))
        continue;
      jm = jx = x;
    } else if (y > 0) {
      if (!(jxo = settled_out(F, x, y)))
        continue;
      jm = jy = y;
    } else {
      // both settled: one needs to be decided, to give the test
      // (two constants: this function's own test, if they differ under it)
      int32_t r = is_decided(x) ? decided_site(x) : is_decided(y) ? decided_site(y) : 0;
      bool two_k = !r;
      if (two_k)
        r = (int32_t)F->self_site;
      if (!r || !(jxo = settled_out(F, x, r)) || !(jyo = settled_out(F, y, r)))
        continue;
      if (two_k && jxo == jyo)
        continue;
      if (jxo == jyo) {
        jst = decided(r, jxo);
        jxo = jyo = 0;
      } else {
        jm = r;
        repend = true;
      }
    }
    // (a site another variable's join already uses: leave this one)
    bool clash = false;
    for (uint32_t k = 0; k < J.n; k++) {
      const struct sjoin *jk = sjoins_ref(&J, k);
      clash |= (jx && jk->x == jx) || (jy && jk->y == jy) || (jm && jk->m == jm) ||
               (repend && jk->repend);
    }
    if (clash)
      continue;
    struct sjoin jn = {var, jm, jx, jy, jst, jxo, jyo, repend};
    sjoins_push(&J, jn);
  }
  // No variable, but each side's only pending call site has the same test
  // (the arms of `c ? f(&b) : g(&b)`): merge them too. Nothing else can
  // refer to either site alone afterwards, as neither ran on the other
  // side.
  if (J.n == 0 && F->nsites > 1) {
    int32_t x = 0, y = 0;
    bool one = true;
    for (uint32_t i = 0; i < into->owned.n && one; i++)
      if (ownvec_ref(&into->owned, i)->ver)
        one = !x || x == ownvec_ref(&into->owned, i)->ver, x = ownvec_ref(&into->owned, i)->ver;
    for (uint32_t i = 0; i < from->owned.n && one; i++)
      if (ownvec_ref(&from->owned, i)->ver)
        one = !y || y == ownvec_ref(&from->owned, i)->ver, y = ownvec_ref(&from->owned, i)->ver;
    if (one && x && y && x != y && same_pred(F, x, y)) {
      struct sjoin j0 = {-1, x < y ? x : y, x, y, 0, 0, 0, false};
      sjoins_push(&J, j0);
    }
  }
  int32_t krep = -1;
  for (uint32_t k = 0; k < J.n && krep < 0; k++)
    if (sjoins_ref(&J, k)->repend)
      krep = (int32_t)k;
  bool selfrep = krep >= 0 && sjoins_ref(&J, krep)->m == (int32_t)F->self_site;
  // (the pseudo site pending on one side: an untagged entry that differs
  // is joined as each side's outcomes have it, as for a repend)
  int32_t kself = -1;
  for (uint32_t k = 0; k < J.n; k++)
    if (F->self_site && sjoins_ref(&J, k)->m == (int32_t)F->self_site)
      kself = (int32_t)k;
  struct LT(ownvec, r) out = F->jscratch;
  ownvec_clear(&out);
  ownvec_reserve(F->A, &out, into->owned.n + from->owned.n);
  uint32_t a = 0, b = 0;
  while (a < into->owned.n || b < from->owned.n) {
    // (a status tag survives a join only if both sides have it, or the
    // other side has decided that status)
    bool ina = b == from->owned.n || (a < into->owned.n && ownvec_ref(&into->owned, a)->ord <
                                                               ownvec_ref(&from->owned, b)->ord);
    bool inb = !ina && (a == into->owned.n ||
                        ownvec_ref(&from->owned, b)->ord < ownvec_ref(&into->owned, a)->ord);
    struct ownent e, f;
    if (ina) {
      e = ownvec_get(&into->owned, a);
      f = e;
      f.bits = lookup_own(F, from, ord_place(F, e.ord)).bits;
      f.where = 0;
      f.ver = f.okb = f.errb = 0;
      f.via = -1;
    } else if (inb) {
      f = ownvec_get(&from->owned, b);
      struct owninfo d = lookup_own(F, into, ord_place(F, f.ord));
      e = f;
      e.bits = d.bits;
      e.where = d.where;
      e.ver = e.okb = e.errb = 0;
      e.via = -1;
    } else {
      e = ownvec_get(&into->owned, a);
      f = ownvec_get(&from->owned, b);
    }
    struct ownent o = e, m = e;
    m.bits = e.bits | f.bits;
    if (!m.where)
      m.where = f.where;
    // (carried through one spelling only if every side that moved it says so)
    {
      bool em = e.bits & (MOVED | FREED), fm = f.bits & (MOVED | FREED);
      m.via = em && fm ? (e.via == f.via ? e.via : -1) : em ? e.via : fm ? f.via : -1;
    }
    int32_t kx = -1, ky = -1;
    for (uint32_t k = 0; k < J.n; k++) {
      if (sjoins_ref(&J, k)->m && e.ver && e.ver == sjoins_ref(&J, k)->x)
        kx = (int32_t)k;
      if (sjoins_ref(&J, k)->m && f.ver && f.ver == sjoins_ref(&J, k)->y)
        ky = (int32_t)k;
    }
    bool ta = kx >= 0, tb = ky >= 0;
    int32_t kk = ta ? kx : tb ? ky : krep >= 0 && e.bits != f.bits ? krep : -1;
    if (kk < 0 && kself >= 0 && e.bits != f.bits)
      kk = kself;
    // the pseudo site pending anew: its old tags are about values the
    // local no longer holds, so they count as their joined bits
    if (selfrep && (e.ver == (int32_t)F->self_site || f.ver == (int32_t)F->self_site)) {
      ta = tb = false;
      kk = krep;
    }
    if (ta && tb && kx != ky)
      kk = -1; // tagged by two different joins: neither
    if (kk >= 0) {
      m.ver = (uint8_t)sjoins_ref(&J, kk)->m;
      m.okb = m.errb = 0;
      if (ta) {
        m.okb |= e.okb;
        m.errb |= e.errb;
      } else {
        fold_out(&m, sjoins_ref(&J, kk)->xo, e.bits);
      }
      if (tb) {
        m.okb |= f.okb;
        m.errb |= f.errb;
      } else {
        fold_out(&m, sjoins_ref(&J, kk)->yo, f.bits);
      }
    } else if (!ina && !inb && e.ver && e.ver == f.ver) {
      m.okb |= f.okb;
      m.errb |= f.errb;
    } else {
      m.ver = m.okb = m.errb = 0;
    }
    if (inb || m.bits != o.bits || m.ver != o.ver || m.okb != o.okb || m.errb != o.errb ||
        m.via != o.via)
      changed = true;
    ownvec_push(F->A, &out, m);
    if (!inb)
      a++;
    if (!ina)
      b++;
  }
  F->jscratch = into->owned;
  into->owned = out;
  // fresh (fields hold nothing yet) on one side only: the fields' entries
  // join both sides' defaults, rather than taking the fresh side's
  for (uint32_t i = 0; i < from->fresh.n; i++)
    if (!ivec_has_sorted(&into->fresh, ivec_get(&from->fresh, i)))
      changed |= join_fresh_fields(F, into, from, ivec_get(&from->fresh, i));
  for (uint32_t i = 0; i < into->fresh.n; i++)
    if (!ivec_has_sorted(&from->fresh, ivec_get(&into->fresh, i)))
      changed |= join_fresh_fields(F, into, from, ivec_get(&into->fresh, i));
  for (uint32_t i = 0; i < from->fresh.n; i++)
    if (ivec_insert_sorted(F->A, &into->fresh, ivec_get(&from->fresh, i)))
      changed = true;
  // zeroed only if zeroed on both sides
  for (uint32_t i = into->zeroed.n; i-- > 0;)
    if (!ivec_has_sorted(&from->zeroed, ivec_get(&into->zeroed, i))) {
      ivec_erase_sorted(&into->zeroed, ivec_get(&into->zeroed, i));
      changed = true;
    }
  changed |= join_map(F, &into->outer, &from->outer, 0);
  changed |= join_map(F, &into->inner, &from->inner, 1);
  changed |= join_map(F, &into->marks, &from->marks, 2);
  changed |= join_map(F, &into->alias, &from->alias, 3);
  for (uint32_t i = 0; i < into->alias.n; i++) {
    int32_t q = vmap_ref(&into->alias, i)->var;
    if (q >= (int32_t)F->fn->vars.n && iset_size(vmap_ref(&into->alias, i)->s) &&
        !iset_has(vmap_ref(&into->alias, i)->s, ALIAS_UNKNOWN) &&
        !iset_size(vm_get(&from->alias, q))) {
      vmap_at(&into->alias, i)->s =
          alias_cap(F, iset_add(F->A, vmap_ref(&into->alias, i)->s, ALIAS_UNKNOWN), -1);
      changed = true;
    }
  }
  // a status: the call sites of both sides, and 0 (something else) for a
  // side that has none; what it would mean as this function's result,
  // only if both sides agree
  for (uint32_t i = 0; i < into->status.n; i++)
    if (!vm_get(&from->status, vmap_ref(&into->status, i)->var) &&
        !iset_has(vmap_ref(&into->status, i)->s, 0)) {
      vmap_at(&into->status, i)->s = iset_add(F->A, vmap_ref(&into->status, i)->s, 0);
      changed = true;
    }
  for (uint32_t i = 0; i < from->status.n; i++) {
    const struct iset *old = vm_get(&into->status, vmap_ref(&from->status, i)->var);
    const struct iset *u =
        iset_union(F->A, old ? old : iset_one(F->A, 0), vmap_ref(&from->status, i)->s);
    for (uint32_t k = 0; k < J.n; k++)
      if (vmap_ref(&from->status, i)->var == sjoins_ref(&J, k)->var)
        u = iset_one(F->A, sjoins_ref(&J, k)->st ? sjoins_ref(&J, k)->st
                                                 : sjoins_ref(&J, k)->m); // see above
    if (!iset_eq(u, old)) {
      vm_set(F->A, &into->status, vmap_ref(&from->status, i)->var, u);
      changed = true;
    }
  }
  // a status variable joined on the pseudo site with no status of its own
  // on the from side; and on the pseudo site pending anew, what other
  // variables held of it is about the old values (a copy of the local)
  for (uint32_t k = 0; k < J.n; k++)
    if (sjoins_ref(&J, k)->var >= 0 && !vm_get(&from->status, sjoins_ref(&J, k)->var)) {
      vm_set(F->A, &into->status, sjoins_ref(&J, k)->var,
             iset_one(F->A, sjoins_ref(&J, k)->st ? sjoins_ref(&J, k)->st : sjoins_ref(&J, k)->m));
      changed = true;
    }
  if (selfrep)
    for (uint32_t i = into->status.n; i-- > 0;) {
      const struct iset *t = vmap_ref(&into->status, i)->s;
      if (vmap_ref(&into->status, i)->var == sjoins_ref(&J, krep)->var || iset_size(t) != 1)
        continue;
      int32_t x = iset_get(t, 0);
      if (x == (int32_t)F->self_site ||
          (is_decided(x) && decided_site(x) == (int32_t)F->self_site)) {
        vm_erase(&into->status, vmap_ref(&into->status, i)->var);
        changed = true;
      }
    }
  for (uint32_t i = into->okv.n; i-- > 0;)
    if (!iset_eq(vmap_ref(&into->okv, i)->s, vm_get(&from->okv, vmap_ref(&into->okv, i)->var))) {
      vm_erase(&into->okv, vmap_ref(&into->okv, i)->var);
      changed = true;
    }
  for (uint32_t i = into->stl.n; i-- > 0;)
    if (!iset_eq(vmap_ref(&into->stl, i)->s, vm_get(&from->stl, vmap_ref(&into->stl, i)->var))) {
      vm_erase(&into->stl, vmap_ref(&into->stl, i)->var);
      changed = true;
    }
  // what a borrow equals holds after the join only if it held on both sides
  for (uint32_t i = into->same.n; i-- > 0;) {
    const struct iset *a = vmap_ref(&into->same, i)->s,
                      *b = vm_get(&from->same, vmap_ref(&into->same, i)->var);
    if (iset_size(b) != 1 || iset_size(a) != 1 || iset_get(b, 0) != iset_get(a, 0)) {
      vm_erase(&into->same, vmap_ref(&into->same, i)->var);
      changed = true;
    }
  }
  return changed;
}

// ---------------------------------------------------------------------------
// Values

lifetimes(r) static struct LT(absval, r) av_unknown(void) {
  struct LT(absval, r) v;
  memset(&v, 0, sizeof v);
  v.k = V_UNKNOWN;
  v.place = v.addr = -1;
  v.ann.lt = LT_NONE;
  v.ann.rec = -1;
  v.inner_owner = -1;
  v.callee = CALLEE_NONE;
  v.arm_a = v.arm_b = -1;
  v.rloan = -1;
  v.ann.lt2 = LT_NONE;
  return v;
}

// The values satisfying `x REL k`: an interval, or everything but one
// value (ne).
struct rset {
  bool ne;
  int64_t lo, hi;
};

static struct rset rel_set(uint8_t rel, int64_t k) {
  struct rset s = {false, INT64_MIN, INT64_MAX};
  switch (rel) {
  case LENDLE_REL_EQ: s.lo = s.hi = k; break;
  case LENDLE_REL_NE: s.ne = true; s.lo = s.hi = k; break;
  case LENDLE_REL_LT: s.hi = k == INT64_MIN ? k : k - 1; break;
  case LENDLE_REL_LE: s.hi = k; break;
  case LENDLE_REL_GT: s.lo = k == INT64_MAX ? k : k + 1; break;
  case LENDLE_REL_GE: s.lo = k; break;
  case REL_ZERO_OR_M1: s.lo = s.hi = 0; break;
  default: break;
  }
  return s;
}

// Whether a value known to be in E is a success (in P), a failure (not in
// P), or either.
static uint8_t outcome(struct rset e, struct rset p) {
  if (!e.ne && !p.ne) {
    if (p.lo <= e.lo && e.hi <= p.hi)
      return OUT_OK;
    if (e.hi < p.lo || e.lo > p.hi)
      return OUT_ERR;
    return OUT_UNKNOWN;
  }
  if (!e.ne) { // P is everything but p.lo
    if (e.hi < p.lo || e.lo > p.lo)
      return OUT_OK;
    if (e.lo == p.lo && e.hi == p.lo)
      return OUT_ERR;
    return OUT_UNKNOWN;
  }
  if (!p.ne) // E is everything but e.lo
    return p.lo == e.lo && p.hi == e.lo ? OUT_ERR : OUT_UNKNOWN;
  return e.lo == p.lo ? OUT_OK : OUT_UNKNOWN;
}

// outcome(), for a value known to be in E, of a status that succeeds when
// it is (not) pk. ok_unless(K) with K negative is read as the POSIX
// convention: the status is K or not negative (return_stmt holds a body to
// it), so `n < 0` tests failure exactly (f10).
static uint8_t status_outcome(struct rset e, uint8_t prel, int64_t pk) {
  struct rset p = rel_set(prel, pk);
  // (0 or -1 and nothing else: whichever of the two E holds)
  if (prel == REL_ZERO_OR_M1) {
    bool has0 = e.ne ? e.lo != 0 : e.lo <= 0 && 0 <= e.hi;
    bool has_m1 = e.ne ? e.lo != -1 : e.lo <= -1 && -1 <= e.hi;
    return has0 && !has_m1 ? OUT_OK : has_m1 && !has0 ? OUT_ERR : OUT_UNKNOWN;
  }
  if (prel == LENDLE_REL_NE && pk < 0 && !e.ne) {
    bool has_k = e.lo <= pk && pk <= e.hi, has_pos = e.hi >= 0;
    if (has_k && !has_pos)
      return OUT_ERR;
    if (!has_k && has_pos)
      return OUT_OK;
  }
  return outcome(e, p);
}

// What `x REL k` says about this function's own result, as a status.
lifetimes(r) static uint8_t site_outcome(const struct LT(fa, r) *F, int32_t site, int64_t k) {
  const struct LT(sig, r) *cs = site_sig(F, site);
  return outcome(rel_set(LENDLE_REL_EQ, k), rel_set(cs->ok_rel, cs->ok_k));
}

lifetimes(r) static uint8_t self_outcome(const struct LT(fa, r) *F, uint8_t rel, int64_t k) {
  if (!F->self->status)
    return OUT_UNKNOWN;
  return outcome(rel_set(rel, k), rel_set(F->self->ok_rel, F->self->ok_k));
}

lifetimes(r) static void repoint_check(struct LT(fa, r) *F, int32_t e);

lifetimes(r) static struct LT(absval, r) val(const struct LT(fa, r) *F, int32_t e) {
  if (e < 0)
    return av_unknown();
  if (u8s_get(&F->has_val, e))
    return absvals_get(&F->vals, e);
  const struct lendle_node *n = ir_node(F->nodes, e);
  if (n->kind == LENDLE_N_FULL)
    return val(F, n->a);
  if (n->kind == LENDLE_N_ICAST && n->op != LENDLE_C_LTOR)
    return val(F, n->a);
  struct LT(absval, r) v = av_unknown();
  if (n->flags & LENDLE_F_NPC)
    v.k = V_NULL;
  // a constant the CFG gave no element of its own (`ok = true`, a cast
  // of 1): as stmt() would have it
  if (n->flags & LENDLE_F_ICONST) {
    v.k = V_SCALAR;
    v.okc = self_outcome(F, LENDLE_REL_EQ, n->ival);
    if (n->ival >= 0 && n->ival < KONST_MAX)
      v.status = iset_one(F->A, konst(n->ival));
  }
  return v;
}

lifetimes(r) static bool shared_source(const struct LT(fa, r) *F, int32_t e);

// A field, element or dereference (storage, when it is a place).
static bool storage_node(const struct lendle_node *n) {
  return n->kind == LENDLE_N_MEMBER || n->kind == LENDLE_N_INDEX ||
         (n->kind == LENDLE_N_UNARY && n->op == LENDLE_U_DEREF);
}

lifetimes(r) static int32_t pointee_of(struct LT(fa, r) *F, const struct LT(state, r) *S,
                                       int32_t e);

// The place an lvalue expression denotes, -1 if none. Every spelling of
// one place gives the same place: x, (x), *&x, (&x)->f is x.f, (&x)[0] is
// x, &*p is p (see pointee_of). What has no place (a global, storage a
// call returned, one of two places) is -1, and the callers that need one
// fail closed (untracked_why).
lifetimes(r) static int32_t place_of(struct LT(fa, r) *F, const struct LT(state, r) *S,
                                     int32_t e) {
  if (e < 0)
    return -1;
  struct lendle_nodes nodes = F->nodes;
  const struct lendle_node *n = ir_node(nodes, e);
  if (n->kind == LENDLE_N_VAR) {
    struct lendle_vars vars = F->vars;
    return ir_var(vars, n->var)->local ? n->var : -1;
  }
  if (n->kind == LENDLE_N_COMPLIT)
    return n->var; // its hidden variable (-1 at file scope)
  if (n->kind == LENDLE_N_MEMBER) {
    if (n->field < 0)
      return -1;
    int32_t b = n->op ? pointee_of(F, S, n->a) : place_of(F, S, n->a);
    if (b < 0)
      return -1;
    return p_field(F, b, n->field);
  }
  if ((n->kind == LENDLE_N_UNARY && n->op == LENDLE_U_DEREF) || n->kind == LENDLE_N_INDEX)
    return pointee_of(F, S, n->a);
  if (n->kind == LENDLE_N_ICAST && (n->op == LENDLE_C_NOOP || n->op == LENDLE_C_LBITCAST))
    return place_of(F, S, n->a);
  if (n->kind == LENDLE_N_FULL)
    return place_of(F, S, n->a);
  return -1;
}

// The place a pointer rvalue points to (*e, e->f's base, e[i]'s element):
// *p for p's value, a[] for an array decayed to a pointer, x itself for
// &x; -1 if none.
lifetimes(r) static int32_t pointee_of(struct LT(fa, r) *F, const struct LT(state, r) *S,
                                       int32_t e) {
  if (e < 0)
    return -1;
  struct lendle_nodes nodes = F->nodes;
  const struct lendle_node *n = ir_node(nodes, e);
  if (n->kind == LENDLE_N_ICAST || n->kind == LENDLE_N_ECAST) {
    if (n->op == LENDLE_C_LTOR) {
      int32_t b = place_of(F, S, n->a);
      return b < 0 ? -1 : p_deref(F, b);
    }
    if (n->op == LENDLE_C_DECAY) {
      int32_t b = place_of(F, S, n->a);
      return b < 0 ? -1 : p_index(F, b);
    }
    if (n->op == LENDLE_C_NOOP || n->op == LENDLE_C_BITCAST)
      return pointee_of(F, S, n->a);
    return -1;
  }
  // &x: x (so *&x, (&x)->f and (&x)[0] are x, x.f and x)
  if (n->kind == LENDLE_N_UNARY && n->op == LENDLE_U_ADDR)
    return place_of(F, S, n->a);
  if (n->kind == LENDLE_N_FULL)
    return pointee_of(F, S, n->a);
  // (f(), p)->x: the last operand
  if (n->kind == LENDLE_N_BINARY && n->op == LENDLE_B_COMMA)
    return pointee_of(F, S, n->b);
  if (n->kind == LENDLE_N_BINARY && n->op == LENDLE_B_ADDITIVE)
    return pointee_of(F, S, (ir_node(nodes, n->a)->flags & LENDLE_F_PTR) ? n->a : n->b);
  // *q++ = c: q's value, stepped, points where q does
  if (n->kind == LENDLE_N_UNARY && n->op == LENDLE_U_INCDEC && (n->flags & LENDLE_F_PTR)) {
    int32_t b = place_of(F, S, n->a);
    return b < 0 ? -1 : p_deref(F, b);
  }
  // (p = q)->x: what p points to now
  if (n->kind == LENDLE_N_BINARY && n->op == LENDLE_B_ASSIGN) {
    int32_t b = place_of(F, S, n->a);
    return b < 0 ? -1 : p_deref(F, b);
  }
  return -1;
}

// Why lvalue e (or the pointer whose pointee it is, with `ptr`) names no
// place. Globals aren't flow-tracked (README, "What is not checked"):
// that limit is the one place lendle may stay silent. Everything else it
// can't name is an error where it matters (fail closed).
enum { UT_NONE, UT_GLOBAL, UT_CALL, UT_COND, UT_OTHER };
lifetimes(r) static uint8_t untracked_why(const struct LT(fa, r) *F, int32_t e, bool ptr) {
  struct lendle_nodes nodes = F->nodes;
  for (int d = 0; e >= 0 && d < 64; d++) {
    const struct lendle_node *n = ir_node(nodes, e);
    if (!ptr) {
      if (n->kind == LENDLE_N_VAR)
        return ir_var(F->vars, n->var)->local ? UT_NONE : UT_GLOBAL;
      if (n->kind == LENDLE_N_COMPLIT)
        return n->var >= 0 ? UT_NONE : UT_GLOBAL;
      if (n->kind == LENDLE_N_MEMBER && n->field < 0)
        return UT_OTHER;
      if (n->kind == LENDLE_N_MEMBER) {
        ptr = n->op != 0;
        e = n->a;
        continue;
      }
      if ((n->kind == LENDLE_N_UNARY && n->op == LENDLE_U_DEREF) || n->kind == LENDLE_N_INDEX) {
        ptr = true;
        e = n->a;
        continue;
      }
      if (n->kind == LENDLE_N_FULL || (n->kind == LENDLE_N_ICAST && (n->op == LENDLE_C_NOOP ||
                                                                    n->op == LENDLE_C_LBITCAST))) {
        e = n->a;
        continue;
      }
      if (n->kind == LENDLE_N_CALL)
        return UT_CALL;
      return UT_OTHER;
    }
    // a pointer value
    if (n->kind == LENDLE_N_ICAST || n->kind == LENDLE_N_ECAST) {
      if (n->op == LENDLE_C_LTOR || n->op == LENDLE_C_DECAY)
        ptr = false;
      else if (n->op != LENDLE_C_NOOP && n->op != LENDLE_C_BITCAST)
        return UT_OTHER;
      e = n->a;
      continue;
    }
    // &x, and q++ (q's value): the lvalue
    if (n->kind == LENDLE_N_UNARY && (n->op == LENDLE_U_ADDR || n->op == LENDLE_U_INCDEC)) {
      ptr = false;
      e = n->a;
      continue;
    }
    if (n->kind == LENDLE_N_FULL) {
      e = n->a;
      continue;
    }
    if (n->kind == LENDLE_N_BINARY && n->op == LENDLE_B_COMMA) {
      e = n->b;
      continue;
    }
    if (n->kind == LENDLE_N_BINARY && n->op == LENDLE_B_ADDITIVE) {
      e = (ir_node(nodes, n->a)->flags & LENDLE_F_PTR) ? n->a : n->b;
      continue;
    }
    if (n->kind == LENDLE_N_BINARY && n->op == LENDLE_B_ASSIGN) {
      ptr = false;
      e = n->a;
      continue;
    }
    if (n->kind == LENDLE_N_CALL)
      return UT_CALL;
    if (n->kind == LENDLE_N_COND)
      return UT_COND;
    return UT_OTHER;
  }
  return UT_OTHER;
}

// ---------------------------------------------------------------------------
// Liveness

// What each element reads (gen) and overwrites or ends (def).
lifetimes(r) static void compute_use_def(struct LT(fa, r) *F) {
  const struct lendle_fn *fn = F->fn;
  struct lendle_nodes nodes = F->nodes;
  struct lendle_vars vars = F->vars;
  uint32_t total = 0;
  F->estart = u32s_new(F->A, fn->blocks.n + 1);
  for (uint32_t b = 0; b < fn->blocks.n; b++) {
    *u32s_at(&F->estart, b) = total;
    total += ir_block(fn->blocks, b)->elems.n;
  }
  *u32s_at(&F->estart, fn->blocks.n) = total;
  // &end given to strtol's endptr isn't a use of end: strtol only writes
  // it (so a loop that frees the string isn't held up by last turn's end),
  // and the call defines it
  struct LT(u8s, r) out_only = u8s_znew(F->A, fn->nodes.n + 1);
  struct LT(i32s, r) out_def = i32s_new(F->A, fn->nodes.n + 1);
  for (uint32_t k = 0; k < fn->nodes.n; k++)
    *i32s_at(&out_def, k) = -1;
  for (uint32_t k = 0; k < fn->nodes.n; k++) {
    const struct lendle_node *c = ir_node(nodes, k);
    if (c->kind != LENDLE_N_CALL || c->sig < 0)
      continue;
    const struct LT(sig, r) *cs = sigs_ref(F->sigs, c->sig);
    for (uint32_t i = 0; i < c->list.n / 2 && i < cs->np; i++) {
      // strtol's endptr, T *ref(a) *uninit out
      bool wo = (cs->builtin == B_STRTOL && (int32_t)i == cs->out_i) ||
                (i32s_get(&cs->ilt, i) != LT_NONE && anns_ref(&cs->params, i)->is_uninit &&
                 anns_ref(&cs->params, i)->when == LENDLE_WHEN_ALWAYS &&
                 !anns_ref(&cs->params, i)->pointee_const);
      if (!wo)
        continue;
      int32_t x = ir_id(c->list, 2 * i);
      while (x >= 0 && (ir_node(nodes, x)->kind == LENDLE_N_ICAST ||
                        ir_node(nodes, x)->kind == LENDLE_N_ECAST))
        x = ir_node(nodes, x)->a;
      if (x >= 0 && ir_node(nodes, x)->kind == LENDLE_N_UNARY &&
          ir_node(nodes, x)->op == LENDLE_U_ADDR && ir_node(nodes, x)->a >= 0 &&
          ir_node(nodes, ir_node(nodes, x)->a)->kind == LENDLE_N_VAR &&
          ir_var(vars, ir_node(nodes, ir_node(nodes, x)->a)->var)->local &&
          i32s_get(&out_def, k) < 0) {
        *u8s_at(&out_only, ir_node(nodes, x)->a) = 1;
        *i32s_at(&out_def, k) = ir_node(nodes, ir_node(nodes, x)->a)->var;
      }
    }
  }
  F->gen_var = i32s_new(F->A, total + 1);
  F->gen_node = i32s_new(F->A, total + 1);
  F->def_var = i32s_new(F->A, total + 1);
  for (uint32_t b = 0; b < fn->blocks.n; b++) {
    const struct lendle_block *bb = ir_block(fn->blocks, b);
    for (uint32_t i = 0; i < bb->elems.n; i++) {
      uint32_t e = u32s_get(&F->estart, b) + i;
      *i32s_at(&F->gen_var, e) = *i32s_at(&F->gen_node, e) = *i32s_at(&F->def_var, e) = -1;
      const struct lendle_elem *el = ir_elem(bb->elems, i);
      if (el->kind == LENDLE_E_END) {
        *i32s_at(&F->def_var, e) = el->var;
        continue;
      }
      const struct lendle_node *n = ir_node(nodes, el->node);
      if (i32s_get(&out_def, el->node) >= 0)
        *i32s_at(&F->def_var, e) = i32s_get(&out_def, el->node);
      if (n->kind == LENDLE_N_VAR) {
        if (ir_var(vars, n->var)->local && !(n->flags & LENDLE_F_ASSIGN_LHS) &&
            !u8s_get(&out_only, el->node)) {
          *i32s_at(&F->gen_var, e) = n->var;
          *i32s_at(&F->gen_node, e) = el->node;
        }
      } else if (n->kind == LENDLE_N_BINARY && n->op == LENDLE_B_ASSIGN) {
        if (ir_node(nodes, n->a)->kind == LENDLE_N_VAR)
          *i32s_at(&F->def_var, e) = ir_node(nodes, n->a)->var;
      } else if (n->kind == LENDLE_N_DECL) {
        *i32s_at(&F->def_var, e) = n->var;
      } else if (n->kind == LENDLE_N_COMPLIT && n->var >= 0) {
        *i32s_at(&F->def_var, e) = n->var;
      } else if ((n->kind == LENDLE_N_ICAST ||
                  (n->kind == LENDLE_N_UNARY && n->op == LENDLE_U_ADDR)) &&
                 n->a >= 0 && ir_node(nodes, n->a)->kind == LENDLE_N_COMPLIT &&
                 ir_node(nodes, n->a)->var >= 0) {
        *i32s_at(&F->gen_var, e) = ir_node(nodes, n->a)->var; // a compound literal is read
        *i32s_at(&F->gen_node, e) = el->node;
      }
    }
  }
}

// Reverse post-order of the blocks reachable from the entry.
lifetimes(r) static void compute_rpo(struct LT(fa, r) *F) {
  const struct lendle_fn *fn = F->fn;
  uint32_t nb = fn->blocks.n;
  struct LT(u8s, r) seen = u8s_znew(F->A, nb + 1);
  struct LT(i32s, r) stk = i32s_new(F->A, nb + 1);
  struct LT(u32s, r) pos = u32s_new(F->A, nb + 1);
  struct LT(ivec, r) post = {NULL, 0, 0};
  ivec_reserve(F->A, &post, nb);
  uint32_t sp = 0;
  *i32s_at(&stk, sp) = fn->entry;
  *u32s_at(&pos, sp++) = 0;
  *u8s_at(&seen, fn->entry) = 1;
  while (sp) {
    int32_t b = i32s_get(&stk, sp - 1);
    struct lendle_list succs = ir_block(fn->blocks, b)->succs;
    if (u32s_get(&pos, sp - 1) < succs.n) {
      int32_t s = ir_id(succs, (*u32s_at(&pos, sp - 1))++);
      if (s >= 0 && !u8s_get(&seen, s)) {
        *u8s_at(&seen, s) = 1;
        *i32s_at(&stk, sp) = s;
        *u32s_at(&pos, sp++) = 0;
      }
      continue;
    }
    ivec_push(F->A, &post, b);
    sp--;
  }
  ivec_clear(&F->order);
  ivec_reserve(F->A, &F->order, post.n);
  for (uint32_t i = post.n; i-- > 0;)
    ivec_push(F->A, &F->order, ivec_get(&post, i));
}

// Backward liveness to a fixpoint: a worklist seeded in post-order,
// revisiting a block's predecessors only when its live-in set changes.
lifetimes(r) static void compute_liveness(struct LT(fa, r) *F) {
  const struct lendle_fn *fn = F->fn;
  uint32_t nb = fn->blocks.n, nw = F->nwords;
  F->live_in = u64s_znew(F->A, (size_t)nb * nw + 1);
  F->live_out = u64s_znew(F->A, (size_t)nb * nw + 1);
  struct LT(u64s, r) in = u64s_new(F->A, nw + 1);
  struct LT(u64s, r) out = u64s_new(F->A, nw + 1);
  // a deque of blocks: pop at the back, push at the front
  uint32_t cap = nb + 1;
  struct LT(i32s, r) dq = i32s_new(F->A, cap);
  struct LT(u8s, r) queued = u8s_znew(F->A, nb + 1);
  uint32_t head = 0, count = 0;
  for (uint32_t i = 0; i < F->order.n; i++) {
    *i32s_at(&dq, (head + count) % cap) = ivec_get(&F->order, i);
    count++;
    *u8s_at(&queued, ivec_get(&F->order, i)) = 1;
  }
  bool first = true;
  while (count) {
    int32_t b = i32s_get(&dq, (head + count - 1) % cap);
    count--;
    *u8s_at(&queued, b) = 0;
    words_zero(&out, 0, nw);
    struct lendle_list succs = ir_block(fn->blocks, b)->succs;
    for (uint32_t k = 0; k < succs.n; k++) {
      int32_t s = ir_id(succs, k);
      if (s < 0)
        continue;
      for (uint32_t w = 0; w < nw; w++)
        *u64s_at(&out, w) |= u64s_get(&F->live_in, (uint32_t)s * nw + w);
    }
    words_copy(&in, 0, &out, 0, nw);
    for (uint32_t e = u32s_get(&F->estart, b + 1); e-- > u32s_get(&F->estart, b);) {
      if (i32s_get(&F->def_var, e) >= 0)
        bit_reset(&in, (uint32_t)i32s_get(&F->def_var, e));
      if (i32s_get(&F->gen_var, e) >= 0)
        bit_set(&in, (uint32_t)i32s_get(&F->gen_var, e));
    }
    uint32_t row = (uint32_t)b * nw;
    bool inChanged = first || !words_eq(&in, 0, &F->live_in, row, nw);
    bool outChanged = !words_eq(&out, 0, &F->live_out, row, nw);
    if (inChanged || outChanged) {
      first = false;
      words_copy(&F->live_in, row, &in, 0, nw);
      words_copy(&F->live_out, row, &out, 0, nw);
      if (inChanged) {
        struct lendle_list preds = ir_block(fn->blocks, b)->preds;
        for (uint32_t k = 0; k < preds.n; k++) {
          int32_t p = ir_id(preds, k);
          if (p >= 0 && !u8s_get(&queued, p)) {
            *u8s_at(&queued, p) = 1;
            head = (head + cap - 1) % cap;
            *i32s_at(&dq, head) = p;
            count++;
          }
        }
      }
    }
  }
}

// The nearest later use of v after the current element: breadth-first
// over the CFG, successors in order, stopping at redefinitions (rustc's
// rule for "borrow later used here"). Only computed for notes.
lifetimes(r) static lendle_loc later_use(struct LT(fa, r) *F, int32_t v) {
  if (v < 0)
    return F->held_loc; // an argument of the call there
  if (F->cur_block < 0)
    return 0;
  const struct lendle_fn *fn = F->fn;
  struct lendle_nodes nodes = F->nodes;
  F->bstamp++;
  ivec_clear(&F->queue);
  int32_t b = F->cur_block;
  uint32_t from = F->cur_idx + 1;
  for (uint32_t q = 0;; q++) {
    bool killed = false;
    for (uint32_t e = u32s_get(&F->estart, b) + from; e < u32s_get(&F->estart, b + 1); e++) {
      if (i32s_get(&F->gen_var, e) == v)
        return ir_node(nodes, i32s_get(&F->gen_node, e))->loc;
      if (i32s_get(&F->def_var, e) == v) {
        killed = true;
        break;
      }
    }
    if (!killed) {
      struct lendle_list succs = ir_block(fn->blocks, b)->succs;
      for (uint32_t k = 0; k < succs.n; k++) {
        int32_t s = ir_id(succs, k);
        if (s >= 0 && u32s_get(&F->block_stamp, s) != F->bstamp) {
          *u32s_at(&F->block_stamp, s) = F->bstamp;
          ivec_push(F->A, &F->queue, s);
        }
      }
    }
    if (q >= F->queue.n)
      return 0;
    b = ivec_get(&F->queue, q);
    from = 0;
  }
}

// ---------------------------------------------------------------------------
// Loans in scope: loan -> a variable holding it that is live after the
// current element. Fills scope_loan/scope_var, sorted by loan.

lifetimes(r) static void scope_add(struct LT(fa, r) *F, const struct iset *s,
                                   int32_t v) {
  for (uint32_t i = 0; i < iset_size(s); i++) {
    int32_t l = iset_get(s, i);
    if (u32s_get(&F->loan_stamp, l) == F->stamp)
      continue;
    *u32s_at(&F->loan_stamp, l) = F->stamp;
    *i32s_at(&F->loan_var, l) = v;
    ivec_push(F->A, &F->scope_loan, l);
    ivec_push(F->A, &F->scope_var, v);
  }
}

// A ref(return) out-parameter of this function (what it points to counts
// as live to the end: the caller gets it).
lifetimes(r) static bool is_retout(const struct LT(fa, r) *F, int32_t v) {
  for (uint32_t i = 0; i < F->retout.n; i++)
    if (ivec_get(&F->retout, i) == v)
      return true;
  return false;
}

// Which of variable v's loan sets in_scope leaves out (scope_skip): 1 its
// own (outer), 2 what it points to (inner).
lifetimes(r) static uint8_t scope_skipped(const struct LT(fa, r) *F, int32_t v) {
  uint8_t r = 0;
  for (uint32_t i = 0; i < F->scope_skip.n; i++)
    if (ivec_get(&F->scope_skip, i) / 2 == v)
      r |= ivec_get(&F->scope_skip, i) % 2 ? 2 : 3;
  return r;
}

lifetimes(r) static uint32_t in_scope(struct LT(fa, r) *F,
                                      const struct LT(state, r) *S) {
  double t0 = F->T->profile ? prof_now() : 0;
  ivec_clear(&F->scope_loan);
  ivec_clear(&F->scope_var);
  if (!F->has_live_after && !iset_size(F->held) && !F->retout.n)
    return 0;
  if (F->loan_stamp.n < F->loans.n) {
    uint32_t n = F->loans.n * 2;
    F->loan_stamp = u32s_znew(F->A, n);
    F->loan_var = i32s_znew(F->A, n);
    F->stamp = 0;
  }
  F->stamp++;
  for (uint32_t w = 0; w < F->nwords && F->has_live_after; w++) {
    uint64_t bits = u64s_get(&F->cur, w);
    while (bits) {
      int32_t v = (int32_t)(w * 64 + (uint32_t)__builtin_ctzll(bits));
      bits &= bits - 1;
      if (v == F->def_cur)
        continue;
      uint8_t skip = scope_skipped(F, v);
      if (!(skip & 1))
        scope_add(F, vm_get(&S->outer, v), v);
      if (!(skip & 2))
        scope_add(F, vm_get(&S->inner, v), v);
    }
  }
  // what a ref(return) out-parameter points to: the caller gets it
  for (uint32_t i = 0; i < F->retout.n; i++) {
    int32_t v = ivec_get(&F->retout, i);
    if (!(scope_skipped(F, v) & 2))
      scope_add(F, vm_get(&S->inner, v), v);
  }
  scope_add(F, F->held, -1);
  // sort by loan, stably (insertion sort for the usual short lists; a
  // merge sort for long ones: a struct with thousands of borrowed fields)
  uint32_t n = F->scope_loan.n;
  struct LT(ivec, r) *L = &F->scope_loan, *V = &F->scope_var;
  if (n > 32 && F->loans.n / 8 <= n) {
    // most loans are in scope: read them off in order
    uint32_t k = 0;
    for (uint32_t l = 0; l < F->loans.n; l++)
      if (u32s_get(&F->loan_stamp, l) == F->stamp) {
        *ivec_at(L, k) = (int32_t)l;
        *ivec_at(V, k++) = i32s_get(&F->loan_var, l);
      }
    if (F->T->profile)
      prof_add(P_SCOPE, prof_now() - t0);
    return n;
  }
  if (n > 32) {
    if (F->sort_l.n < n) {
      F->sort_l = i32s_new(F->A, n * 2);
      F->sort_v = i32s_new(F->A, n * 2);
    }
    // (each pass merges runs of w from L into the scratch, then copies back)
    struct LT(i32s, r) *b = &F->sort_l, *bv = &F->sort_v;
    for (uint32_t w = 1; w < n; w *= 2) {
      for (uint32_t lo = 0; lo < n; lo += 2 * w) {
        uint32_t mid = lo + w < n ? lo + w : n, hi = lo + 2 * w < n ? lo + 2 * w : n;
        uint32_t i = lo, j = mid, k = lo;
        while (i < mid || j < hi) {
          if (j >= hi || (i < mid && ivec_get(L, i) <= ivec_get(L, j))) {
            *i32s_at(b, k) = ivec_get(L, i);
            *i32s_at(bv, k++) = ivec_get(V, i++);
          } else {
            *i32s_at(b, k) = ivec_get(L, j);
            *i32s_at(bv, k++) = ivec_get(V, j++);
          }
        }
      }
      for (uint32_t i = 0; i < n; i++) {
        *ivec_at(L, i) = i32s_get(b, i);
        *ivec_at(V, i) = i32s_get(bv, i);
      }
    }
    if (F->T->profile)
      prof_add(P_SCOPE, prof_now() - t0);
    return n;
  }
  for (uint32_t i = 1; i < n; i++) {
    int32_t l = ivec_get(L, i), v = ivec_get(V, i);
    uint32_t j = i;
    while (j > 0 && ivec_get(L, j - 1) > l) {
      *ivec_at(L, j) = ivec_get(L, j - 1);
      *ivec_at(V, j) = ivec_get(V, j - 1);
      j--;
    }
    *ivec_at(L, j) = l;
    *ivec_at(V, j) = v;
  }
  if (F->T->profile)
    prof_add(P_SCOPE, prof_now() - t0);
  return n;
}

// ---------------------------------------------------------------------------
// Checks

lifetimes(r) static bool err(struct LT(fa, r) *F, lendle_loc loc, int kind, int nargs,
                             const char *a0, const char *a1) {
  if (!F->reporting)
    return false;
  return diag_error(F->D, loc, kind, nargs, a0, a1);
}

lifetimes(r) static void note(struct LT(fa, r) *F, lendle_loc loc, int kind, int nargs,
                              const char *a0) {
  if (F->reporting)
    diag_note(F->D, loc, kind, nargs, a0, NULL);
}

// The first `upto` projections of P pass through a shared reference.
lifetimes(r) static bool through_ref(const struct LT(fa, r) *F, int32_t p, uint32_t upto) {
  uint32_t n = p_depth(F, p);
  for (uint32_t k = 0; k < upto && k < n; k++)
    if (p_proj(F, p, k) == PK_DEREF) {
      struct ann a = place_ann(F, p_prefix(F, p, k));
      if (a.is_ptr && a.kind == LENDLE_PK_REF)
        return true;
    }
  return false;
}

// Check an access to P against the loans in scope.
lifetimes(r) static void access(struct LT(fa, r) *F, const struct LT(state, r) *S,
                                int32_t p, int acc, lendle_loc loc, int32_t self_loan) {
  if (!F->reporting || p < 0)
    return;
  const struct iset *held = F->held;
  if ((acc == A_MOVE || acc == A_FREE) && F->held_own)
    F->held = iset_union(F->A, held, F->held_own);
  uint32_t n = in_scope(F, S);
  F->held = held;
  for (uint32_t i = 0; i < n; i++) {
    int32_t id = ivec_get(&F->scope_loan, i);
    if (id == self_loan || iset_has(F->access_except, id))
      continue;
    struct loan L = loans_get(&F->loans, id);
    if (L.param >= 0 || L.region >= 0 || L.place < 0)
      continue;
    if (!overlap(F, L.place, p))
      continue;
    // A borrow of data behind a shared reference only depends on that
    // reference's loans (inherited when it was made): nothing done to the
    // base can invalidate it, as in Rust's NLL.
    if (through_ref(F, L.place, p_depth(F, L.place)))
      continue;
    // Reading a pointer just to go through it: the access to what it
    // points to is checked by the consumer.
    if (acc == A_READSHALLOW && p_depth(F, L.place) > p_depth(F, p))
      continue;
    // p = ... only overwrites p: loans of what p points to (*p, p.q->x)
    // aren't touched (a shallow write, as in Rust's NLL).
    if (acc == A_ASSIGN && p_depth(F, L.place) > p_depth(F, p)) {
      bool deref = false;
      for (uint32_t k = p_depth(F, p); k < p_depth(F, L.place); k++)
        if (p_proj(F, L.place, k) == PK_DEREF)
          deref = true;
      if (deref)
        continue;
    }
    int k;
    switch (acc) {
    case A_READ:
    case A_READSHALLOW:
      if (!L.mut)
        continue;
      k = LENDLE_D_UseWhileMut;
      break;
    case A_BORROWSHARED:
      if (!L.mut)
        continue;
      k = LENDLE_D_SharedWhileMut;
      break;
    case A_BORROWMUT:
      k = L.mut ? LENDLE_D_MutTwice : LENDLE_D_MutWhileShared;
      break;
    case A_WRITE:
    case A_ASSIGN:
      k = LENDLE_D_AssignBorrowed;
      break;
    case A_MOVE:
      k = LENDLE_D_MoveBorrowed;
      break;
    default:
      k = LENDLE_D_FreeBorrowed;
      break;
    }
    int32_t holder = ivec_get(&F->scope_var, i);
    if (err(F, loc, k, 1, place_name(F, p), NULL)) {
      note(F, L.loc, LENDLE_N_BorrowHere, 1, place_name(F, L.place));
      lendle_loc u = later_use(F, holder);
      if (u)
        note(F, u, LENDLE_N_UsedLater, 0, NULL);
    }
    return; // one error per access
  }
}

// A pointer read back out of an unannotated slot (t[i], *pp) carries the
// shared loans stored with it (see store): writing through it, or lending
// it mutably, is a mutable use of what those loans borrow, checked against
// the other loans in scope (not the slot's own).
lifetimes(r) static void slot_mut_use(struct LT(fa, r) *F, const struct LT(state, r) *S,
                                      const struct iset *ref(r) ls, int acc, lendle_loc loc) {
  if (!F->reporting || !iset_size(ls))
    return;
  const struct iset *saved = F->access_except;
  F->access_except = ls;
  for (uint32_t i = 0; i < iset_size(ls); i++) {
    struct loan L = loans_get(&F->loans, iset_get(ls, i));
    if (L.place >= 0 && L.param < 0 && L.region < 0 && !L.mut)
      access(F, S, L.place, acc, loc, -1);
  }
  F->access_except = saved;
}

// The first pointer P goes through that was read out of an unannotated
// slot (an element or *pp, not a variable), or -1.
lifetimes(r) static int32_t slot_prefix(const struct LT(fa, r) *F, int32_t p) {
  for (uint32_t k = 1; k < p_depth(F, p); k++) {
    if (p_proj(F, p, k) != PK_DEREF)
      continue;
    int32_t q = p_prefix(F, p, k);
    struct ann qa = place_ann(F, q);
    if (qa.is_ptr && !qa.is_array && !qa.fn_ptr && qa.kind == LENDLE_PK_NONE)
      return q;
  }
  return -1;
}

// Every owned pointer on the way to P (and P itself, if `self`) must still
// hold a value.
lifetimes(r) static void own_use(struct LT(fa, r) *F, const struct LT(state, r) *S,
                                 int32_t p, lendle_loc loc, bool self, bool free_arg) {
  // the prefix nearest the root that is freed, moved or uninitialized
  // (walked from P up, so each prefix costs O(1) to reach)
  int32_t pk = -1;
  struct owninfo o = {0};
  for (int32_t q = self ? p : (p_depth(F, p) ? places_ref(&F->places, p)->parent : -1); q >= 0;
       q = places_ref(&F->places, q)->depth ? places_ref(&F->places, q)->parent : -1) {
    struct ann a = place_ann(F, q);
    // (an array of owners is not itself a pointer; its elements are
    // untracked)
    if (!ann_own(&a) || a.is_array || places_ref(&F->places, q)->loose)
      continue;
    struct owninfo oq = lookup_own(F, S, q);
    if (oq.bits & (FREED | MOVED | UNINIT)) {
      pk = q;
      o = oq;
    }
  }
  if (pk >= 0) {
    uint32_t k = p_depth(F, pk), n = p_depth(F, p);
    if (o.bits & FREED) {
      if (k == n && free_arg) {
        if (err(F, loc, LENDLE_D_DoubleFree, 1, place_name(F, pk), NULL))
          note(F, o.where, LENDLE_N_FreedHere, 0, NULL);
      } else if (err(F, loc, LENDLE_D_UseFreed, 1, place_name(F, pk), NULL))
        note(F, o.where, LENDLE_N_FreedHere, 0, NULL);
      return;
    }
    if (o.bits & MOVED) {
      if (err(F, loc, LENDLE_D_UseMoved, 1, place_name(F, pk), NULL))
        note(F, o.where, LENDLE_N_MovedHere, 0, NULL);
      return;
    }
    if (o.bits & UNINIT) {
      if (err(F, loc, LENDLE_D_UseUninit, 1, place_name(F, pk), NULL) && (o.bits & COPIED))
        note(F, o.where, LENDLE_N_Info, 1,
             "it holds a bitwise copy made here, of a struct behind a shared borrow: its owned "
             "fields are the source's, not owners, until they are given values of their own");
      return;
    }
  }
}

// Whether a loan is region memory: of a region opened here, or of this
// function's implicit 'region (a 'region parameter, region memory a
// parameter's struct reaches, a 'region result with no region open).
lifetimes(r) static bool region_loan(const struct LT(fa, r) *F, int32_t l) {
  struct loan L = loans_get(&F->loans, l);
  return L.region >= 0 || (L.param >= 0 && L.lt == F->T->s_region);
}

// The region loans of s.
lifetimes(r) static const struct iset *ref(r) region_loans(const struct LT(fa, r) *F,
                                                           const struct iset *ref(r) s) {
  uint32_t m = 0;
  for (uint32_t i = 0; i < iset_size(s); i++)
    if (region_loan(F, iset_get(s, i)))
      m++;
  if (m == iset_size(s))
    return s;
  if (!m)
    return NULL;
  struct iset *r = iset_new(F->A, m);
  m = 0;
  for (uint32_t i = 0; i < iset_size(s); i++)
    if (region_loan(F, iset_get(s, i)))
      *iset_at(r, m++) = iset_get(s, i);
  return r;
}

// Place p is reached through a dereference of a 'region pointer (not the
// root variable itself): what it borrows is region memory.
lifetimes(r) static bool through_region_ptr(const struct LT(fa, r) *F, int32_t p) {
  uint32_t n = p_depth(F, p);
  for (uint32_t k = 1; k < n; k++)
    if (p_proj(F, p, k) == PK_DEREF || p_proj(F, p, k) == PK_INDEX) {
      struct ann pa = place_ann(F, p_prefix(F, p, k));
      if (ann_borrow(&pa) && !pa.is_array && pa.lt == F->T->s_region)
        return true;
    }
  return false;
}

// Loans a borrow of Q also depends on: anything reached through a pointer
// stored in Q's root variable.
// The last shared borrow (a ref pointer) that place Q goes through, past
// its root (a field or an element holding it), or -1.
lifetimes(r) static int32_t shared_base(const struct LT(fa, r) *F, int32_t q) {
  for (int32_t x = q; places_ref(&F->places, x)->depth > 1; x = places_ref(&F->places, x)->parent) {
    if (places_ref(&F->places, x)->pk != PK_DEREF)
      continue;
    int32_t b = places_ref(&F->places, x)->parent;
    struct ann ba = place_ann(F, b);
    if (ann_borrow(&ba) && ba.kind == LENDLE_PK_REF)
      return b;
  }
  return -1;
}

lifetimes(r) static const struct iset *ref(r) field_loans(struct LT(fa, r) *F,
                                                          const struct LT(state, r) *S,
                                                          int32_t p, const struct ann *a);
lifetimes(r) static const struct iset *ref(r) inherited(struct LT(fa, r) *F,
                                                        const struct LT(state, r) *S,
                                                        int32_t q) {
  if (!p_has_deref(F, q))
    return NULL;
  int32_t root = p_root(F, q);
  // region memory reached through a 'region pointer stored in the root's
  // memory (&r->cells[i], *j->items[i]): it depends on the region, not on
  // the borrow of the root (region memory isn't borrowed exclusively)
  if (through_region_ptr(F, q))
    return region_loans(F, iset_union(F->A, vm_get(&S->outer, root), vm_get(&S->inner, root)));
  // through a shared borrow stored in the root's memory (&F->sigs[i],
  // with sigs a ref(r)): it lives as long as that borrow, whatever the
  // path to it (Rust: a shared reference is Copy, so a reborrow through
  // one isn't bounded by the borrows it was reached through)
  int32_t sb = shared_base(F, q);
  if (sb >= 0) {
    struct ann ba = place_ann(F, sb);
    return field_loans(F, S, sb, &ba);
  }
  const struct iset *r = NULL;
  if (is_borrow_var(F, root))
    r = vm_get(&S->outer, root);
  // &r->field through `S<a> *mut(b) r` lives for b, like Rust's
  // &mut r.field: S's own lifetimes stay inside what it points to (the
  // new borrow's inner loans). Only a path that goes on through a pointer
  // stored in *r (&r->ptr[i], with ptr a ref(a)) is bounded by them too.
  struct ann ra = var_ann(F, root);
  uint32_t n = p_depth(F, q), from = ra.is_ptr && !ra.is_array ? 1 : 0;
  bool deeper = false;
  for (uint32_t k = from; k < n && !deeper; k++)
    deeper = p_proj(F, q, k) == PK_DEREF;
  return deeper ? iset_union(F->A, r, vm_get(&S->inner, root)) : r;
}

lifetimes(r) static const char *ref(r) dest_name(const struct LT(fa, r) *F, struct dest d) {
  if (d.kind == DEST_RETURN)
    return "return value";
  if (d.kind == DEST_GLOBAL)
    return "global";
  if (d.kind == DEST_PLACE)
    return place_name(F, d.id);
  struct LT(sbuf, r) b = {NULL, 0, 0};
  sb_add(F->A, &b, "parameter of ");
  sb_add(F->A, &b, d.id == CALLEE_FNPTR ? "function pointer" : ir_str(F->tu->strs, d.id));
  return b.s;
}

lifetimes(r) static const char *ref(r) callee_name(const struct LT(fa, r) *F, lendle_id c,
                                                   const char *ref(r) dflt) {
  if (c == CALLEE_FNPTR)
    return "function pointer";
  if (c < 0)
    return dflt;
  return ir_str(F->tu->strs, c);
}

// Own fields of the struct P points to must be moved/freed/null before P
// is freed, and valid before P is moved.
// The owned fields of struct storage SP (record REC), and those of structs
// nested in it by value. Whether it reported.
// The state says something about a place below P.
lifetimes(r) static bool has_entries_below(struct LT(fa, r) *F, const struct LT(state, r) *S,
                                           int32_t p) {
  p = canon(F, S, p);
  if (!places_ref(&F->places, p)->has_child)
    return false;
  uint32_t dp = p_depth(F, p);
  for (uint32_t i = 0; i < S->owned.n; i++) {
    int32_t q = ord_place(F, ownvec_ref(&S->owned, i)->ord);
    if (p_depth(F, q) > dp && is_prefix(F, p, q))
      return true;
  }
  return false;
}

lifetimes(r) static bool check_rec_fields(struct LT(fa, r) *F, const struct LT(state, r) *S,
                                          int32_t p, int32_t sp, lendle_id rec, bool freeing,
                                          lendle_loc loc, uint32_t depth) {
  const struct lendle_record *R = ir_record(F->tu->records, rec);
  if (!R->has_def || R->is_union || depth > FIELD_DEPTH)
    return false;
  for (uint32_t i = 0; i < R->fields.n; i++) {
    struct ann fa;
    int32_t fp = field_place(F, sp, ir_id(R->fields, i), &fa);
    if (fp < 0)
      continue; // an array of owners: its elements aren't tracked (k05)
    if (!ann_own(&fa)) {
      if (struct_owns(F, &fa) && check_rec_fields(F, S, p, fp, fa.rec, freeing, loc, depth + 1))
        return true;
      continue;
    }
    if (fa.is_array)
      continue;
    struct owninfo o = lookup_own(F, S, fp);
    if (loose_at(F, S, fp)) {
      // an element of many: what one of them holds can't be told, but if
      // none was ever released, all of them still hold their values
      if (freeing && none_released(o.bits, INIT | UNKNOWN)) {
        err(F, loc, LENDLE_D_FreeLeaksField, 2, place_name(F, p), place_name(F, fp));
        return true;
      }
      continue;
    }
    if (freeing) {
      if (o.bits & (INIT | UNKNOWN)) {
        err(F, loc, LENDLE_D_FreeLeaksField, 2, place_name(F, p), place_name(F, fp));
        return true;
      }
    } else if (o.bits & (MOVED | FREED | UNINIT)) {
      if (err(F, loc, LENDLE_D_MovePartial, 2, place_name(F, p), place_name(F, fp)))
        if (o.where)
          note(F, o.where, (o.bits & FREED) ? LENDLE_N_FreedHere : LENDLE_N_MovedHere, 0, NULL);
      return true;
    } else if (fa.is_ptr && !fa.is_array && fa.rec >= 0 && has_entries_below(F, S, fp) &&
               check_rec_fields(F, S, p, p_deref(F, fp), fa.rec, false, loc, depth + 1)) {
      // what an owned field points to goes with it: free(o->in->data) then
      // moving o gives away o->in without its data
      return true;
    }
  }
  return false;
}

lifetimes(r) static void check_fields(struct LT(fa, r) *F,
                                      const struct LT(state, r) *S, int32_t p,
                                      bool freeing, lendle_loc loc) {
  struct ann a = place_ann(F, p);
  // (an array of owned pointers, T *own *own used as one: if none of them
  // was ever released, freeing it leaks every one)
  if (ann_own(&a) && a.rec < 0 && a.inner_kind == LENDLE_PK_OWN && freeing &&
      loose_at(F, S, p_deref(F, p)) &&
      none_released(lookup_own(F, S, p_deref(F, p)).bits, INIT | UNKNOWN)) {
    err(F, loc, LENDLE_D_FreeLeaksField, 2, place_name(F, p), place_name(F, p_deref(F, p)));
    return;
  }
  if (!ann_own(&a) || a.rec < 0)
    return;
  // returned as fresh memory (alloc_like, 'void *own'): its owned fields
  // are taken to hold nothing, whatever they hold now
  if (F->moving_fresh && !freeing)
    return;
  check_rec_fields(F, S, p, p_deref(F, p), a.rec, freeing, loc, 0);
}

// Local borrows of a struct or of a pointer remember what they point to
// (S->alias), so moving or freeing a field through one (a = b; free(a->x))
// moves or frees it in the original as well (b->x), and the original's own
// rules apply: put back before returning if it is borrowed from the
// caller, valid before it is moved or freed, freed before its scope ends.
//
// Only an exact alias (one known target) carries moves over. When what a
// borrow points to isn't known exactly (it came from a call, from a
// `void *`, from either of two places, or from too deep or too wide a
// path: ALIAS_UNKNOWN in its set), a field moved out through it has to be
// put back through it before it is reassigned or goes out of scope
// (moved_through), as for a parameter at return; its loan keeps the
// original from being used meanwhile.

lifetimes(r) static bool tracks_alias(struct LT(fa, r) *F, int32_t v) {
  if (!is_borrow_var(F, v))
    return false;
  struct lendle_vars vars = F->vars;
  lendle_id t = ir_var(vars, v)->type;
  if (t < 0 || ir_type(F->tu->types, t)->is_array)
    return false;
  lendle_id pt = ir_type(F->tu->types, t)->pointee;
  if (pt < 0)
    return false;
  struct ann pa = type_ann(F, pt);
  // void *: a callback's context; what it points to is typed again later
  return pa.is_ptr || (pa.rec >= 0 && !pa.is_array) || ir_type(F->tu->types, pt)->is_void;
}

// The one place a set of alias targets names, or -1.
static int32_t alias_one(const struct iset *ts) {
  return iset_size(ts) == 1 && iset_get(ts, 0) != ALIAS_UNKNOWN ? iset_get(ts, 0) : -1;
}

// P with its first k projections replaced by place T.
lifetimes(r) static int32_t rebase(struct LT(fa, r) *F, int32_t p, uint32_t k, int32_t t) {
  uint32_t n = p_depth(F, p);
  for (uint32_t j = k + 1; j <= n; j++) {
    int32_t q = p_prefix(F, p, j);
    t = place_child(F, t, places_ref(&F->places, q)->pk, places_ref(&F->places, q)->field);
  }
  return t;
}

// Whether S->alias has entries for places other than variables (a field
// or an element holding a pointer; place ids past the variables').
lifetimes(r) static bool alias_deep(const struct LT(fa, r) *F, const struct LT(state, r) *S) {
  return S->alias.n && vmap_ref(&S->alias, S->alias.n - 1)->var >= (int32_t)F->fn->vars.n;
}

// P (whose projection k is a deref of the pointer place before it, which
// has alias targets ts) with that pointer replaced by each target.
lifetimes(r) static const struct iset *ref(r)
    rebase_targets(struct LT(fa, r) * F, int32_t p, uint32_t k, const struct iset *ref(r) ts) {
  struct ann pa = place_ann(F, p_prefix(F, p, k + 1));
  const struct iset *r = NULL;
  for (uint32_t i = 0; i < iset_size(ts); i++) {
    int32_t t = iset_get(ts, i);
    if (t == ALIAS_NULL)
      continue; // points nowhere on that path
    if (t == ALIAS_UNKNOWN) {
      r = iset_add(F->A, r, ALIAS_UNKNOWN);
      continue;
    }
    // *a itself is the target whatever its type says (void *); a path
    // into it needs the same struct
    if (p_depth(F, p) > k + 1) {
      struct ann ta = place_ann(F, t);
      if (ta.is_ptr != pa.is_ptr || ta.rec != pa.rec || ta.is_array) {
        r = iset_add(F->A, r, ALIAS_UNKNOWN);
        continue;
      }
    }
    r = iset_add(F->A, r, rebase(F, p, k + 1, t));
  }
  return r;
}

// The places P also names through the alias of the pointer it is reached
// through (*a... -> t..., a variable's; w.h->s -> v.s, a field's;
// t[i]->s, an element's), with ALIAS_UNKNOWN if that pointer may point
// somewhere else too. The first pointer on P's path with an alias is
// used; what it leads to is resolved further by canon.
lifetimes(r) static const struct iset *ref(r) aliases_at(struct LT(fa, r) *F,
                                                         const struct LT(state, r) *S, int32_t p,
                                                         uint32_t depth);
lifetimes(r) static const struct iset *ref(r) aliases(struct LT(fa, r) *F,
                                                      const struct LT(state, r) *S, int32_t p) {
  return aliases_at(F, S, p, 0);
}
lifetimes(r) static const struct iset *ref(r) aliases_at(struct LT(fa, r) *F,
                                                         const struct LT(state, r) *S, int32_t p,
                                                         uint32_t depth) {
  if (p < 0 || !p_has_deref(F, p))
    return NULL;
  if (!alias_deep(F, S)) {
    // only variables have aliases: the pointer must be p's root
    if (p_proj(F, p, 0) != PK_DEREF)
      return NULL;
    const struct iset *ts = vm_get(&S->alias, p_root(F, p));
    return iset_size(ts) ? rebase_targets(F, p, 0, ts) : NULL;
  }
  int32_t key = -1;
  uint32_t kk = 0;
  const struct iset *kts = NULL;
  for (int32_t q = p; places_ref(&F->places, q)->depth > 0; q = places_ref(&F->places, q)->parent) {
    if (places_ref(&F->places, q)->pk != PK_DEREF)
      continue;
    int32_t b = places_ref(&F->places, q)->parent;
    const struct iset *ts = vm_get(&S->alias, b);
    if (iset_size(ts)) {
      key = b;
      kk = places_ref(&F->places, b)->depth;
      kts = ts;
    }
  }
  if (key < 0)
    return NULL;
  const struct iset *r = rebase_targets(F, p, kk, kts);
  // pw = &w, w.h -> {&u, &v}: pw->h->s is w.h->s, which is u.s or v.s
  // (one exact step, then what the place it leads to names: k11)
  int32_t t = alias_one(r);
  if (t >= 0 && t != p && p_has_deref(F, t) && depth < 4) {
    const struct iset *more = aliases_at(F, S, t, depth + 1);
    if (iset_size(more) > 1)
      return more;
  }
  return r;
}

// What a pointer value points to, as places (for S->alias): the place
// itself, or, when that is reached through an exact alias, its target.
lifetimes(r) static const struct iset *ref(r) targets(struct LT(fa, r) *F,
                                                      const struct LT(state, r) *S,
                                                      const struct LT(absval, r) *v) {
  if (v->arm_a >= 0) {
    struct LT(absval, r) x = val(F, v->arm_a);
    struct LT(absval, r) y = val(F, v->arm_b);
    return iset_union(F->A, targets(F, S, &x), targets(F, S, &y));
  }
  if (v->k == V_NULL)
    return NULL; // points nowhere: nothing can be moved through it
  if (v->rawp)
    return iset_one(F->A, ALIAS_UNKNOWN); // a raw pointer: not followed
  int32_t q = -1;
  if (v->has_addr)
    q = v->decayed ? p_index(F, v->addr) : v->addr; // a = t->arr: its elements
  else if (v->has_place && v->ann.is_ptr && v->ann.kind != LENDLE_PK_NONE)
    q = p_deref(F, v->place);
  // (arithmetic on a pointer into many elements points into the same ones)
  if (q >= 0 && v->derived && !places_ref(&F->places, q)->many)
    q = -1;
  if (q < 0)
    return iset_one(F->A, ALIAS_UNKNOWN); // a call result, arithmetic, ...
  // memory behind a raw pointer has no state: a borrow made of it (in
  // unsafe code) is its own place from then on, as one made of the raw
  // value is (h80)
  if (places_ref(&F->places, q)->rawd)
    return iset_one(F->A, ALIAS_UNKNOWN);
  const struct iset *as = aliases(F, S, q);
  int32_t one = alias_one(as);
  return iset_one(F->A, one >= 0 ? one : q);
}

// What variable `self` points to after it is given v. Places through
// self's old value are gone with it, and paths are kept short and sets
// small, so a cursor walking a list (n = n->next) or a tree with many
// children doesn't grow new places or sets per iteration.
lifetimes(r) static const struct iset *ref(r)
    alias_cap(const struct LT(fa, r) * F, const struct iset *ref(r) ts, int32_t self) {
  uint32_t n = iset_size(ts), keep = 0;
  for (uint32_t i = 0; i < n; i++)
    if (iset_get(ts, i) >= ALIAS_NULL ||
        (p_root(F, iset_get(ts, i)) != self && p_depth(F, iset_get(ts, i)) <= ALIAS_DEPTH))
      keep++;
  if (keep == n && n <= ALIAS_MAX)
    return ts;
  if (keep > ALIAS_MAX)
    return iset_one(F->A, ALIAS_UNKNOWN);
  const struct iset *r = iset_one(F->A, ALIAS_UNKNOWN);
  for (uint32_t i = 0; i < n; i++)
    if (iset_get(ts, i) < ALIAS_NULL && p_root(F, iset_get(ts, i)) != self &&
        p_depth(F, iset_get(ts, i)) <= ALIAS_DEPTH)
      r = iset_add(F->A, r, iset_get(ts, i));
  return r;
}

lifetimes(r) static const struct iset *ref(r) alias_targets(struct LT(fa, r) *F,
                                                            const struct LT(state, r) *S,
                                                            const struct LT(absval, r) *v,
                                                            int32_t self) {
  return alias_cap(F, targets(F, S, v), self);
}

// Fields and elements that hold a pointer are followed like local
// borrows (docs/core.md, "Places"): `w.h = &v` makes w.h an alias of v,
// so w.h->s is v.s, and a free or move through either name is seen
// through both. The entry is kept on the place the store names after
// canon (t->slot = &a with t = &s: s.slot), and only when that place is
// one storage location the analysis can name (precise_key). A store
// through a pointer it can't name may change any place of that shape:
// those entries are forgotten. An element of an array of more than one
// pointer stands for all of them: its entry only grows (a weak update).
// A field or element with no entry may point anywhere (unknown).

// Whether pointer place P is followed as an alias (a non-owning pointer
// to a struct, a pointer or void, as for variables: tracks_alias).
lifetimes(r) static bool tracks_alias_at(struct LT(fa, r) *F, int32_t p) {
  if (places_ref(&F->places, p)->pk == PK_ROOT)
    return tracks_alias(F, p);
  if (places_ref(&F->places, p)->loose)
    return false;
  // (a union member shares its storage with the others, which a store
  // to one of them changes behind its back)
  for (int32_t q = p; places_ref(&F->places, q)->depth > 0; q = places_ref(&F->places, q)->parent)
    if (places_ref(&F->places, q)->pk == PK_FIELD &&
        ir_field(F->tu->fields, places_ref(&F->places, q)->field)->rec >= 0 &&
        ir_record(F->tu->records, ir_field(F->tu->fields, places_ref(&F->places, q)->field)->rec)
            ->is_union)
      return false;
  lendle_id t = places_ref(&F->places, p)->type;
  if (t < 0 || !ir_type(F->tu->types, t)->is_ptr || ir_type(F->tu->types, t)->is_array ||
      ir_type(F->tu->types, t)->fn_ptr)
    return false;
  struct ann a = place_ann(F, p);
  if (ann_own(&a))
    return false;
  lendle_id pt = ir_type(F->tu->types, t)->pointee;
  if (pt < 0)
    return false;
  struct ann pa = type_ann(F, pt);
  return pa.is_ptr || (pa.rec >= 0 && !pa.is_array) || ir_type(F->tu->types, pt)->is_void;
}

// An element of an array of more than one: one place stands for every
// element, so what is known about it only grows.
lifetimes(r) static bool summary_place(const struct LT(fa, r) *F, int32_t p) {
  return places_ref(&F->places, p)->many;
}

// Place P (after canon) names one storage location: every pointer on its
// path owns what it points to (it is the only way there), or is a
// parameter the body hasn't pointed elsewhere (what callers pass don't
// overlap, as in Rust).
lifetimes(r) static bool precise_key(struct LT(fa, r) *F, const struct LT(state, r) *S, int32_t p) {
  if (places_ref(&F->places, p)->loose)
    return false;
  for (int32_t q = p; places_ref(&F->places, q)->depth > 0; q = places_ref(&F->places, q)->parent) {
    if (places_ref(&F->places, q)->pk != PK_DEREF)
      continue;
    int32_t b = places_ref(&F->places, q)->parent;
    struct ann ba = place_ann(F, b);
    if (ann_own(&ba))
      continue;
    if (places_ref(&F->places, b)->pk == PK_ROOT && is_param(F, b) && !vm_get(&S->alias, b))
      continue;
    return false;
  }
  return true;
}

// Forget every field or element entry whose place ends with projection
// PK (and field F; for PK_INDEX / PK_DEREF any): a store through a
// pointer that can't be named may have changed it. PK_ROOT: all of them.
lifetimes(r) static void alias_forget_like(struct LT(fa, r) *F, struct LT(state, r) *S, uint8_t pk,
                                           int32_t f) {
  if (!alias_deep(F, S))
    return;
  uint32_t k = 0;
  for (uint32_t i = 0; i < S->alias.n; i++) {
    int32_t q = vmap_ref(&S->alias, i)->var;
    if (q >= (int32_t)F->fn->vars.n &&
        (pk == PK_ROOT || (places_ref(&F->places, q)->pk == pk &&
                           (pk != PK_FIELD || places_ref(&F->places, q)->field == f))))
      continue;
    *vmap_at(&S->alias, k++) = vmap_get(&S->alias, i);
  }
  vmap_truncate(&S->alias, k);
}

// The entry of pointer place P (and what is known below it) is gone: a
// callee may have written it.
lifetimes(r) static void alias_forget_at(struct LT(fa, r) *F, struct LT(state, r) *S, int32_t p) {
  if (!alias_deep(F, S))
    return;
  int32_t c = canon(F, S, p);
  alias_forget_below(F, S, p);
  alias_forget_below(F, S, c);
  if (p_depth(F, p) > 0) {
    vm_erase(&S->alias, p);
    via_changed(F, S, p);
  }
  if (p_depth(F, c) > 0) {
    vm_erase(&S->alias, c);
    via_changed(F, S, c);
  }
  if (!precise_key(F, S, c))
    alias_forget_like(F, S, places_ref(&F->places, c)->pk, places_ref(&F->places, c)->field);
}

// Memory of type T, which a callee can reach (and write, if `wr`): mark
// what it can write (wr_rec, wr_slot), or wr_top for anything (a void *).
lifetimes(r) static void reach_type(struct LT(fa, r) *F, lendle_id t, bool wr, uint32_t depth) {
  if (t < 0 || F->wr_top || depth > 8)
    return;
  uint32_t *seen = u32s_at(&F->wr_seen, 2 * (uint32_t)t + (wr ? 1 : 0));
  if (*seen == F->wstamp)
    return;
  *seen = F->wstamp;
  const struct lendle_type *ty = ir_type(F->tu->types, t);
  if (ty->is_array) {
    reach_type(F, ty->pointee, wr, depth + 1);
    return;
  }
  if (ty->is_ptr) {
    if (ty->fn_ptr || ty->pointee < 0)
      return;
    const struct lendle_type *pt = ir_type(F->tu->types, ty->pointee);
    if (wr)
      *u32s_at(&F->wr_slot, pt->rec >= 0 && !pt->is_ptr && !pt->is_array ? (uint32_t)pt->rec
                                                                         : F->tu->records.n) =
          F->wstamp;
    if (pt->is_void) {
      F->wr_top = true;
      return;
    }
    reach_type(F, ty->pointee, !ty->pointee_const && ty->kind != LENDLE_PK_REF, depth + 1);
    return;
  }
  if (ty->rec < 0)
    return;
  if (wr)
    *u32s_at(&F->wr_rec, ty->rec) = F->wstamp;
  const struct lendle_record *rd = ir_record(F->tu->records, ty->rec);
  for (uint32_t i = 0; i < rd->fields.n; i++)
    reach_type(F, ir_field(F->tu->fields, ir_id(rd->fields, i))->type, wr, depth + 1);
}

// Whether a callee marked by reach_type can write pointer place K.
lifetimes(r) static bool reach_writes(const struct LT(fa, r) *F, int32_t k) {
  if (F->wr_top)
    return true;
  lendle_id t = places_ref(&F->places, k)->type;
  if (t >= 0 && ir_type(F->tu->types, t)->is_ptr && ir_type(F->tu->types, t)->pointee >= 0) {
    const struct lendle_type *pt = ir_type(F->tu->types, ir_type(F->tu->types, t)->pointee);
    uint32_t slot =
        pt->rec >= 0 && !pt->is_ptr && !pt->is_array ? (uint32_t)pt->rec : F->tu->records.n;
    if (u32s_get(&F->wr_slot, slot) == F->wstamp)
      return true;
  }
  int32_t q = k;
  while (places_ref(&F->places, q)->depth > 0 && places_ref(&F->places, q)->pk == PK_INDEX)
    q = places_ref(&F->places, q)->parent;
  if (places_ref(&F->places, q)->depth > 0 && places_ref(&F->places, q)->pk == PK_FIELD &&
      places_ref(&F->places, q)->field >= 0) {
    lendle_id rec = ir_field(F->tu->fields, places_ref(&F->places, q)->field)->rec;
    if (rec >= 0 && u32s_get(&F->wr_rec, rec) == F->wstamp)
      return true;
  }
  return false;
}

// A call (not to the C library) may have written any field or element
// pointer it can reach through its arguments, by any route: a struct
// that points to the holder, a pointer to a pointer, a table of
// pointers, a void * (h74). The entries of those places the callee could
// reach (in memory behind a pointer, or in a variable whose address is
// taken) and write (by the arguments' types) are gone.
lifetimes(r) static void call_forget_reached(struct LT(fa, r) *F, struct LT(state, r) *S,
                                             const struct lendle_node *n) {
  if (!alias_deep(F, S) || (n->sig >= 0 && ir_sig(F->tu->sigs, n->sig)->system))
    return;
  F->wstamp++;
  F->wr_top = false;
  const struct lendle_sig *ts = n->sig >= 0 ? ir_sig(F->tu->sigs, n->sig) : NULL;
  for (uint32_t i = 0; i < n->list.n / 2; i++) {
    int32_t arg = ir_id(n->list, 2 * i);
    lendle_id t = ts && i < ts->params.n ? ir_id(ts->params, i) : ir_node(F->nodes, arg)->type;
    reach_type(F, t, false, 0);
    // (a void * parameter given a typed pointer: the argument's type says
    // more, but the callee may cast it to anything)
  }
  uint32_t k = 0;
  for (uint32_t i = 0; i < S->alias.n; i++) {
    int32_t q = vmap_ref(&S->alias, i)->var;
    if (q >= (int32_t)F->fn->vars.n && (p_has_deref(F, q) || u8s_get(&F->escaped, p_root(F, q))) &&
        reach_writes(F, q))
      continue;
    *vmap_at(&S->alias, k++) = vmap_get(&S->alias, i);
  }
  vmap_truncate(&S->alias, k);
}

// Pointer place P, a field or an element (as written), was given value v
// (ts: what it points to, if known; NULL with `unknown`).
lifetimes(r) static void alias_store(struct LT(fa, r) *F, struct LT(state, r) *S, int32_t p,
                                     const struct iset *ref(r) ts, bool unknown) {
  if (p_depth(F, p) == 0)
    return;
  int32_t c = canon(F, S, p);
  if (c != p && p_depth(F, p) > 0) {
    vm_erase(&S->alias, p);
    via_changed(F, S, p);
  }
  if (p_depth(F, c) == 0)
    return; // *pp = x with pp = &q: q's own entry (store)
  if (!precise_key(F, S, c)) {
    alias_forget_like(F, S, places_ref(&F->places, c)->pk, places_ref(&F->places, c)->field);
    return;
  }
  if (!tracks_alias_at(F, c) || unknown) {
    vm_erase(&S->alias, c);
    via_changed(F, S, c);
    return;
  }
  if (!iset_size(ts))
    ts = iset_one(F->A, ALIAS_NULL);
  if (summary_place(F, c)) {
    const struct iset *old = vm_get(&S->alias, c);
    ts = iset_union(F->A, old ? old : iset_one(F->A, ALIAS_UNKNOWN), ts);
  }
  via_changed(F, S, c);
  vm_set(F->A, &S->alias, c, alias_cap(F, ts, -1));
}

// Struct storage DST got a copy of struct storage SRC: the pointers kept
// in it point where SRC's do.
lifetimes(r) static void alias_copy(struct LT(fa, r) *F, struct LT(state, r) *S, int32_t src,
                                    int32_t dst) {
  if (!alias_deep(F, S) || src == dst || !places_ref(&F->places, src)->has_child)
    return;
  int32_t cd = canon(F, S, dst), cs = canon(F, S, src);
  if (!precise_key(F, S, cd) || overlap(F, cs, cd))
    return;
  uint32_t ds = p_depth(F, cs), m = 0;
  struct LT(i32s, r) keys = i32s_new(F->A, S->alias.n);
  struct LT(isets, r) sets = isets_new(F->A, S->alias.n);
  for (uint32_t i = 0; i < S->alias.n; i++) {
    int32_t q = vmap_ref(&S->alias, i)->var;
    if (q < (int32_t)F->fn->vars.n || p_depth(F, q) <= ds || !is_prefix(F, cs, q))
      continue;
    bool direct = true; // in the struct itself, not behind a pointer in it
    for (int32_t x = q; places_ref(&F->places, x)->depth > ds;
         x = places_ref(&F->places, x)->parent)
      if (places_ref(&F->places, x)->pk == PK_DEREF)
        direct = false;
    int32_t d = direct ? rebase(F, q, ds, cd) : -1;
    if (d >= 0 && !summary_place(F, d)) {
      *i32s_at(&keys, m) = d;
      *isets_at(&sets, m++) = vmap_ref(&S->alias, i)->s;
    }
  }
  for (uint32_t i = 0; i < m; i++) {
    via_changed(F, S, i32s_get(&keys, i));
    vm_set(F->A, &S->alias, i32s_get(&keys, i), isets_get(&sets, i));
  }
}

// The ownership state of P changed to bits: the same in what P names
// through an exact alias.
lifetimes(r) static void set_own_aliases(struct LT(fa, r) *F, struct LT(state, r) *S,
                                         int32_t p, uint8_t bits, lendle_loc where) {
  int32_t t = alias_one(aliases(F, S, p));
  if (t < 0)
    return;
  erase_sub(F, S, t);
  if (p_depth(F, t) == 0)
    mem_forget(S, t);
  set_own(F, S, t, bits, where);
}

// The last pointer on owned place OP's path that doesn't own what it
// points to (o->h in o->h->s, with o owned and h a borrow; v in
// v->items[i].name), or -1: what OP is borrowed through.
lifetimes(r) static int32_t borrow_base(const struct LT(fa, r) *F, int32_t op) {
  for (int32_t q = op; places_ref(&F->places, q)->depth > 0;
       q = places_ref(&F->places, q)->parent) {
    if (places_ref(&F->places, q)->pk != PK_DEREF)
      continue;
    int32_t b = places_ref(&F->places, q)->parent;
    struct ann a = place_ann(F, b);
    if (a.is_ptr && !ann_own(&a))
      return b;
  }
  return -1;
}

// Whether place P is reached through a shared borrow (the last pointer on
// its path that doesn't own what it points to is to const, or ref).
lifetimes(r) static bool shared_behind(const struct LT(fa, r) *F, int32_t p) {
  if (!p_has_deref(F, p))
    return false;
  int32_t b = borrow_base(F, p);
  if (b < 0)
    return false;
  struct ann a = place_ann(F, b);
  return a.pointee_const || a.kind == LENDLE_PK_REF;
}

// Owned place OP (moved out or freed) was reached through a pointer that
// doesn't own what it points to (anywhere on its path: behind an owner
// too, h72), and isn't carried over to an exact alias's target: the
// obligation to put it back is on that pointer (borrow_base), and goes
// with whatever holds it (check_moved_through).
lifetimes(r) static bool moved_through(struct LT(fa, r) *F, const struct LT(state, r) *S,
                                       int32_t op) {
  if (!p_has_deref(F, op) || borrow_base(F, op) < 0)
    return false;
  // (through a variable, a field or an element with an exact alias, it
  // was carried over to the target: the target's own rules apply)
  return alias_one(aliases(F, S, op)) < 0;
}

// The value of variable v (or of place v: a pointer field or element,
// or an owner holding the borrow) is lost (reassigned, freed, moved or
// returned, or its scope ends): fields moved out or freed through a
// borrow it holds must have been put back. (Freeing an owner further
// down, past the borrow, is fine: free(v->items) after freeing the
// names leaves v->items to be put back, not the names.)
lifetimes(r) static void check_moved_through(struct LT(fa, r) *F, const struct LT(state, r) *S,
                                             int32_t v, lendle_loc loc) {
  if (!F->reporting)
    return;
  for (uint32_t i = 0; i < S->owned.n; i++) {
    struct ownent o = ownvec_get(&S->owned, i);
    int32_t op = ord_place(F, o.ord);
    if (!is_prefix(F, v, op) || op == v || !(o.bits & (MOVED | FREED)) || !moved_through(F, S, op))
      continue;
    int32_t b = borrow_base(F, op);
    if (b < 0 || !is_prefix(F, v, b))
      continue;
    if (err(F, loc, LENDLE_D_MovedOutOfBorrowLocal, 2, place_name(F, op), place_name(F, v)))
      note(F, o.where, (o.bits & FREED) ? LENDLE_N_FreedHere : LENDLE_N_MovedHere, 0, NULL);
    return;
  }
}

lifetimes(r) static void do_move(struct LT(fa, r) *F, struct LT(state, r) *S,
                                 int32_t p, lendle_loc loc, bool freeing) {
  if (places_ref(&F->places, p)->rawd)
    return; // (out of memory reached through a raw pointer: unsafe code's business)
  if (through_ref(F, p, p_depth(F, p))) {
    err(F, loc, LENDLE_D_MoveOutOfRef, 1, place_name(F, p), NULL);
    return;
  }
  access(F, S, p, freeing ? A_FREE : A_MOVE, loc, -1);
  struct owninfo o = lookup_own(F, S, p);
  check_fields(F, S, p, freeing, loc);
  // an owner freed, moved or returned takes the borrows it holds with it:
  // what was moved out through them must be back (h72)
  check_moved_through(F, S, p, loc);
  if (canon(F, S, p) != p)
    check_moved_through(F, S, canon(F, S, p), loc);
  uint8_t nb = freeing ? FREED : MOVED;
  if (o.bits == NUL)
    nb = NUL;
  erase_sub(F, S, p);
  if (p_depth(F, p) == 0) {
    mem_forget(S, p_root(F, p));
    vm_erase(&S->same, p); // (what it was moved from is about its old value)
  }
  set_own(F, S, p, nb, loc);
  set_own_aliases(F, S, p, nb, loc);
  // (through an exact alias of a pointer variable: remember the spelling)
  if (nb != NUL && p_depth(F, p) > 0 && p_proj(F, p, 0) == PK_DEREF) {
    int32_t q = canon(F, S, p), t = alias_one(aliases(F, S, p));
    for (uint32_t i = 0; i < S->owned.n; i++) {
      int32_t op = ord_place(F, ownvec_ref(&S->owned, i)->ord);
      if (op != p && (op == q || op == t) && (ownvec_ref(&S->owned, i)->bits & (MOVED | FREED))) {
        ownvec_at(&S->owned, i)->via = p;
        F->any_via = true;
      }
    }
  }
}

// The value of arm `e` of a ?: whose value is v.
lifetimes(r) static struct LT(absval, r) arm_val(const struct LT(fa, r) *F,
                                                 const struct LT(absval, r) *v, int32_t e) {
  struct LT(absval, r) x = val(F, e);
  x.derived = x.derived || v->derived;
  return x;
}

// A struct value moves (Rust: a struct with a Box field is not Copy): the
// owned fields of SRC (a place, or -1 for a value that isn't one) move
// into DST (a place, or -1 when the value leaves: returned or passed by
// value). With no SRC, DST's fields get `bits` (INIT for a call's result).
lifetimes(r) static void move_fields(struct LT(fa, r) *F, struct LT(state, r) *S,
                                     int32_t src, int32_t dst, lendle_id rec, uint8_t bits,
                                     lendle_loc loc, uint32_t depth) {
  const struct lendle_record *R = ir_record(F->tu->records, rec);
  if (!R->has_def || R->is_union || depth > FIELD_DEPTH)
    return;
  for (uint32_t i = 0; i < R->fields.n; i++) {
    int32_t f = ir_id(R->fields, i);
    struct ann fa = type_ann(F, ir_field(F->tu->fields, f)->type);
    int32_t s2 = src >= 0 ? p_field(F, src, f) : -1;
    int32_t d2 = dst >= 0 ? p_field(F, dst, f) : -1;
    // an array field: its one element, if it has one (else its elements
    // aren't tracked: struct place, loose)
    if (fa.is_array && !fa.is_ptr) {
      int32_t si = s2 >= 0 ? p_index(F, s2) : -1, di = d2 >= 0 ? p_index(F, d2) : -1;
      if ((si >= 0 && places_ref(&F->places, si)->loose) ||
          (di >= 0 && places_ref(&F->places, di)->loose))
        continue;
      if (si < 0 && di < 0)
        continue;
      s2 = si;
      d2 = di;
      fa = type_ann(F, places_ref(&F->places, si >= 0 ? si : di)->type);
    }
    if (ann_own(&fa) && !fa.is_array) {
      uint8_t nb = bits;
      if (s2 >= 0) {
        own_use(F, S, s2, loc, true, false);
        nb = lookup_own(F, S, s2).bits & VALID;
        if (!nb)
          nb = INIT;
        do_move(F, S, s2, loc, false);
      }
      if (d2 >= 0) {
        if ((lookup_own(F, S, d2).bits & INIT) && !loose_at(F, S, d2))
          err(F, loc, LENDLE_D_Overwrite, 1, place_name(F, d2), NULL);
        erase_sub(F, S, d2);
        set_own(F, S, d2, nb, nb & COPIED ? loc : 0);
      }
    } else if (struct_owns(F, &fa)) {
      move_fields(F, S, s2, d2, fa.rec, bits, loc, depth + 1);
    }
  }
}

// The struct value v (of struct type rec) moves into DST (-1: it leaves).
lifetimes(r) static void move_struct(struct LT(fa, r) *F, struct LT(state, r) *S,
                                     const struct LT(absval, r) *v, int32_t dst,
                                     lendle_id rec, lendle_loc loc) {
  if (v->arm_a >= 0) {
    struct lendle_nodes nodes = F->nodes;
    int32_t arms[2] = {v->arm_a, v->arm_b};
    for (int k = 0; k < 2; k++) {
      struct LT(absval, r) x = val(F, arms[k]);
      if (ir_node(nodes, arms[k])->flags & LENDLE_F_NPC)
        continue;
      move_struct(F, S, &x, -1, rec, loc);
    }
    if (dst >= 0)
      move_fields(F, S, -1, dst, rec, UNKNOWN, loc, 0);
    return;
  }
  // *dst = *src out of a shared borrow: a bitwise copy, whose owned fields
  // are the source's, not owners of their own: uninitialized until a store
  // gives them values (copy, then replace the owners: f25). Nothing moves
  // out of the source.
  if (dst >= 0 && v->has_place && !v->derived && shared_behind(F, v->place)) {
    move_fields(F, S, -1, dst, rec, UNINIT | COPIED, loc, 0);
    return;
  }
  move_fields(F, S, v->has_place ? v->place : -1, dst, rec, v->own_struct ? INIT : UNKNOWN, loc, 0);
}

// How an untracked value was reached, for the message.
static const char *ref(static) untracked_text(uint8_t why) {
  return why == UT_CALL ? "a call's result"
         : why == UT_COND ? "one of two places (a ?: expression)"
                          : "an expression lendle doesn't follow";
}

// An owned value that no place holds and that isn't a fresh temporary
// (read through a call's result, one of two places, or a form lendle
// doesn't know) can't be moved or freed: nothing would record it (fail
// closed; globals excepted, as they aren't flow-tracked).
lifetimes(r) static bool untracked_own(struct LT(fa, r) *F, const struct LT(absval, r) *v,
                                       const char *what, lendle_loc loc) {
  if (v->own_temp || v->has_place || v->k == V_NULL || v->untracked == UT_GLOBAL)
    return false;
  if (v->k == V_OWN || (v->k == V_UNKNOWN && v->untracked != UT_NONE) ||
      (v->k == V_UNKNOWN && !v->has_addr)) {
    if (F->reporting)
      err(F, loc, LENDLE_D_Untracked, 2, untracked_text(v->untracked), what);
    return true;
  }
  return false;
}

// A value flows into an owned destination. Returns the new ownership bits.
lifetimes(r) static uint8_t flow_own(struct LT(fa, r) *F, struct LT(state, r) *S,
                                     const struct LT(absval, r) *v, struct dest d,
                                     lendle_loc loc) {
  if (v->arm_a >= 0) {
    // c ? p : q moves both p and q
    struct LT(absval, r) x = arm_val(F, v, v->arm_a);
    struct LT(absval, r) y = arm_val(F, v, v->arm_b);
    return (uint8_t)(flow_own(F, S, &x, d, loc) | flow_own(F, S, &y, d, loc));
  }
  if (v->k == V_NULL)
    return NUL;
  if (v->has_place && ann_own(&v->ann) && !v->derived) {
    struct owninfo o = lookup_own(F, S, v->place);
    do_move(F, S, v->place, loc, false);
    uint8_t b = o.bits & VALID;
    return b ? b : INIT;
  }
  if (v->own_temp)
    return INIT;
  if (untracked_own(F, v, "move", loc))
    return UNKNOWN;
  // (a raw pointer made an owner however it is computed, container_of
  // included: check_raw said so, unless in unsafe code)
  if (v->rawp)
    return INIT;
  if (v->k == V_BORROW || v->has_addr || v->derived || (v->has_place && ann_borrow(&v->ann))) {
    if (F->reporting)
      err(F, loc, LENDLE_D_OwnFromBorrow, 1, dest_name(F, d), NULL);
    return UNKNOWN;
  }
  if (v->k == V_RAW) {
    // (a raw pointer made an owner: check_raw said so, unless in unsafe code)
    if (F->reporting && !v->rawp)
      err(F, loc, v->callee == CALLEE_NONE ? LENDLE_D_OwnFromUnannotated : LENDLE_D_OwnFromRaw, 1,
          callee_name(F, v->callee, "?"), NULL);
    return INIT;
  }
  return UNKNOWN;
}

// free(v): frees the place v was read from (both arms of a ?:).
lifetimes(r) static void free_value(struct LT(fa, r) *F, struct LT(state, r) *S,
                                    const struct LT(absval, r) *v, struct dest d,
                                    lendle_loc loc, lendle_loc aloc) {
  if (v->arm_a >= 0 && !v->derived) {
    struct LT(absval, r) x = arm_val(F, v, v->arm_a);
    struct LT(absval, r) y = arm_val(F, v, v->arm_b);
    free_value(F, S, &x, d, loc, aloc);
    free_value(F, S, &y, d, loc, aloc);
    return;
  }
  if (v->has_place && ann_own(&v->ann))
    do_move(F, S, v->place, loc, true);
  else if (untracked_own(F, v, "free", aloc))
    return;
  else if (v->k != V_NULL && !v->own_temp)
    flow_own(F, S, v, d, aloc);
}

// Borrowing struct storage Q whole while an owned field in it is moved
// out or freed (Rust: borrow of a partially moved value). Fields that are
// merely uninitialized are fine (a fresh malloc passed to an init
// function).
lifetimes(r) static void borrow_partial(struct LT(fa, r) *F, const struct LT(state, r) *S,
                                        int32_t q, int32_t shown, lendle_loc loc) {
  for (uint32_t i = 0; i < S->owned.n; i++) {
    int32_t op = ord_place(F, ownvec_ref(&S->owned, i)->ord);
    uint8_t b = ownvec_ref(&S->owned, i)->bits;
    if (op == q || !(b & (MOVED | FREED)) || !is_prefix(F, q, op) ||
        places_ref(&F->places, op)->loose)
      continue;
    if (err(F, loc, LENDLE_D_BorrowPartial, 2, place_name(F, shown), place_name(F, op)))
      note(F, ownvec_ref(&S->owned, i)->where,
           (b & FREED) ? LENDLE_N_FreedHere : LENDLE_N_MovedHere, 0, NULL);
    return;
  }
}

lifetimes(r) static void borrow_at(struct LT(fa, r) *F, struct LT(state, r) *S,
                                   int32_t q, bool mut_dest, int32_t site, lendle_loc loc,
                                   const struct iset *ref(r) *mut(_) out,
                                   struct LT(ivec, r) *created) {
  if (F->reporting && !F->lend_uninit) {
    struct ann qa = place_ann(F, q);
    // (an array of structs too: an argument by decay borrows its elements)
    if (!qa.is_ptr && qa.rec >= 0 && rec_has_own(F, qa.rec, 0)) {
      borrow_partial(F, S, q, q, loc);
      const struct iset *as = aliases(F, S, q);
      for (uint32_t i = 0; i < iset_size(as); i++)
        if (iset_get(as, i) != ALIAS_UNKNOWN)
          borrow_partial(F, S, iset_get(as, i), q, loc);
    }
  }
  int32_t id = mk_loan(F, site, loc, q, mut_dest);
  if (mut_dest)
    same_forget(F, S, q);
  if (through_ref(F, q, p_depth(F, q)) && mut_dest) {
    if (F->reporting)
      err(F, loc, LENDLE_D_MutFromRef, 1, place_name(F, p_prefix(F, q, p_depth(F, q) - 1)), NULL);
  } else
    access(F, S, q, mut_dest ? A_BORROWMUT : A_BORROWSHARED, loc, id);
  *out = iset_add(F->A, *out, id);
  if (created)
    ivec_push(F->A, created, id);
  *out = iset_union(F->A, *out, inherited(F, S, q));
}

// A value flows into a borrow destination (or a temporary borrow for an
// unannotated parameter). Creates the loan(s). Returns the outer loans.
lifetimes(r) static const struct iset *ref(r)
    flow_borrow(struct LT(fa, r) * F, struct LT(state, r) * S, const struct LT(absval, r) * v,
                bool mut_dest, int32_t site, lendle_loc loc, struct LT(ivec, r) * created) {
  const struct iset *r = NULL;
  if (mut_dest && v->has_place && p_depth(F, v->place) > 0 && v->ann.is_ptr && !v->ann.fn_ptr &&
      v->ann.kind == LENDLE_PK_NONE && !v->derived)
    slot_mut_use(F, S, v->outer, A_BORROWMUT, loc);
  if (v->arm_a >= 0) {
    // c ? p : q borrows both p and q
    struct LT(absval, r) x = arm_val(F, v, v->arm_a);
    struct LT(absval, r) y = arm_val(F, v, v->arm_b);
    r = flow_borrow(F, S, &x, mut_dest, site, loc, created);
    return iset_union(F->A, r, flow_borrow(F, S, &y, mut_dest, site, loc, created));
  }
  if (v->k == V_NULL)
    return r;
  if (v->own_temp) {
    if (F->reporting)
      err(F, loc, LENDLE_D_OwnTempBorrowed, 1, callee_name(F, v->callee, ""), NULL);
    return r;
  }
  if (v->has_addr) {
    borrow_at(F, S, v->addr, mut_dest, site, loc, &r, created);
    return r;
  }
  if (v->has_place) {
    if (ann_own(&v->ann) || (v->ann.is_ptr && v->ann.kind == LENDLE_PK_MUT)) {
      borrow_at(F, S, p_deref(F, v->place), mut_dest, site, loc, &r, created);
      return iset_union(F->A, r, v->outer);
    }
    if (v->ann.is_ptr && v->ann.kind == LENDLE_PK_REF && mut_dest) {
      if (F->reporting)
        err(F, loc, LENDLE_D_MutFromRef, 1, place_name(F, v->place), NULL);
      return v->outer;
    }
    return v->outer;
  }
  if (mut_dest && v->k == V_BORROW && v->ann.kind == LENDLE_PK_REF && F->reporting)
    err(F, loc, v->callee >= 0 ? LENDLE_D_MutFromRefResult : LENDLE_D_MutFromRef, 1,
        callee_name(F, v->callee, "value"), NULL);
  return v->outer;
}

static bool lt_in(struct idlist allowed, lendle_id l) {
  for (uint32_t i = 0; i < allowed.n; i++)
    if (idlist_get(&allowed, i) == l)
      return true;
  return false;
}

// This function's implicit 'region outlives one of these lifetimes (see
// r_out): region memory may leave under it.
lifetimes(r) static bool region_outlives_any(const struct LT(fa, r) *F, struct idlist allowed) {
  for (uint32_t i = 0; i < allowed.n; i++)
    for (uint32_t k = 0; k < F->r_out.n; k++)
      if (idlist_get(&allowed, i) == ivec_get(&F->r_out, k))
        return true;
  return false;
}

// Lifetime LT is a lifetime argument of the struct a borrowed parameter
// with one of these lifetimes points to (struct LT(buf, r) *ref(a) b): the
// struct holds borrows of 'r and is itself borrowed for 'a, so 'r outlives
// 'a (Rust's implied bounds), and a borrow of 'r may be returned under 'a
// (&b->ptr[i]). Callers add what was lent under 'r to the result
// (lt_get_implied).
lifetimes(r) static bool arg_outlives_any(const struct LT(fa, r) *F, lendle_id lt,
                                          struct idlist allowed) {
  const struct LT(sig, r) *s = F->self;
  if (lt == LT_NONE || lt == LT_FAILED)
    return false;
  for (uint32_t i = 0; i < s->np; i++) {
    if (!ann_borrow(anns_ref(&s->params, i)) || !lt_in(allowed, i32s_get(&s->plt, i)))
      continue;
    for (uint32_t j = 0; j < idlists_ref(&s->pargs, i)->n; j++)
      if (idlist_get(idlists_ref(&s->pargs, i), j) == lt)
        return true;
  }
  return false;
}

// A borrow with lifetime `have` goes where `want` is needed. Through an
// out-parameter, with either elided, say how to name them.
lifetimes(r) static void lt_mismatch(struct LT(fa, r) *F, lendle_loc loc, int kind, lendle_id have,
                                     lendle_id want) {
  if (err(F, loc, kind, 2, lt_name(F->T, have), lt_name(F->T, want)) &&
      kind == LENDLE_D_StoreOutLt && (have < LT_ELIDED || want < LT_ELIDED))
    note(F, loc, LENDLE_N_Info, 1,
         "an unannotated T **out points to a pointer with a lifetime of its own, as in Rust's "
         "&mut &T; to store another parameter's borrow there, give both one lifetime: "
         "lifetimes(a) void f(const T *ref(a) *out, const T *ref(a) x)");
}

// Loans escaping the function, through the return value (ret) or a store
// into memory the caller can see, must have one of the allowed lifetimes.
enum { ESC_STORE, ESC_RETURN, ESC_STATIC, ESC_REGION, ESC_REGION_OUT, ESC_OUT, ESC_KEPT };

// A kept argument (ESC_KEPT, check_kept) that points to WHAT, which
// doesn't live for the whole program.
lifetimes(r) static bool kept_err(struct LT(fa, r) *F, lendle_loc loc, const char *what,
                                  const char *name) {
  struct LT(sbuf, r) b = {NULL, 0, 0};
  sb_add(F->A, &b, what);
  if (name) {
    sb_add(F->A, &b, "'");
    sb_add(F->A, &b, name);
    sb_add(F->A, &b, "'");
  }
  return err(F, loc, F->kept_va ? LENDLE_D_MayKeepVa : LENDLE_D_MayKeep, 2, b.s,
             callee_name(F, F->kept_callee, "the callee"));
}

lifetimes(r) static bool arena_param(struct LT(fa, r) *F, const struct LT(sig, r) *s, int32_t i);

// The arena parameter that a loan in LS borrows memory inside of (a place
// reached through it), or -1.
lifetimes(r) static int32_t arena_interior(struct LT(fa, r) *F, const struct iset *ls) {
  for (uint32_t i = 0; i < iset_size(ls); i++) {
    struct loan L = loans_get(&F->loans, iset_get(ls, i));
    if (L.place < 0 || p_depth(F, L.place) == 0 || p_proj(F, L.place, 0) != PK_DEREF)
      continue;
    int32_t root = p_root(F, L.place);
    if (is_param(F, root) && arena_param(F, F->self, ir_var(F->vars, root)->param))
      return root;
  }
  return -1;
}

lifetimes(r) static void check_escape(struct LT(fa, r) *F, const struct iset *ls,
                                      struct idlist allowed, lendle_loc loc, int how) {
  // ESC_REGION_OUT: a 'region place the caller can see (through a
  // parameter, or a global), which a region opened here can't fill
  bool out = how == ESC_REGION_OUT;
  if (out)
    how = ESC_REGION;
  // ESC_OUT: *out = x, through an out-parameter T *ref(a) *out
  bool outp = how == ESC_OUT;
  if (outp)
    how = ESC_STORE;
  // ESC_KEPT: given to a callee that may keep it (check_kept): 'static
  bool kept = how == ESC_KEPT;
  if (kept)
    how = ESC_STATIC;
  bool ret = how == ESC_RETURN, st = how == ESC_STATIC, rg = how == ESC_REGION;
  int kLocal = ret  ? LENDLE_D_ReturnLocal
               : st ? LENDLE_D_StaticLocal
               : rg ? LENDLE_D_RegionNeedLocal
                    : LENDLE_D_StoreLocal;
  int kOwned = ret  ? LENDLE_D_ReturnOwnedLocal
               : st ? LENDLE_D_StaticOwned
               : rg ? LENDLE_D_RegionNeedOwned
                    : LENDLE_D_StoreOwnedLocal;
  int kLt = ret ? LENDLE_D_ReturnLtMismatch : st ? LENDLE_D_StaticLt : rg ? LENDLE_D_RegionNeedLt
            : outp ? LENDLE_D_StoreOutLt : LENDLE_D_StoreLtMismatch;
  int kRegion = ret ? LENDLE_D_ReturnRegion : st ? LENDLE_D_StaticRegion : LENDLE_D_StoreRegion;
  lendle_id s_static = F->T->s_static;
  lendle_id first = allowed.n ? idlist_get(&allowed, 0) : LT_FAILED;
  const struct LT(sig, r) *self = F->self;
  // under 'return, an owned result's: a borrow of memory an owner here
  // owns is checked at each return instead (it must be what is returned:
  // check_retout)
  bool defer = ann_own(&self->ret) && lt_in(allowed, F->T->s_return);
  for (uint32_t i = 0; i < iset_size(ls); i++) {
    struct loan L = loans_get(&F->loans, iset_get(ls, i));
    if (L.region >= 0) {
      if (rg && !out)
        continue; // a region opened here, in a place of this function: fine
      if (kept)
        kept_err(F, loc, "region memory", NULL);
      else
        err(F, loc, rg ? LENDLE_D_StoreRegion : kRegion, 0, NULL, NULL);
      return;
    }
    if (L.param == VA_LOAN) {
      if (kept ? kept_err(F, loc, "a pointer read with va_arg", NULL)
               : err(F, loc, kLt, 2, lt_name(F->T, L.lt), lt_name(F->T, first)))
        note(F, L.loc, LENDLE_N_Info, 1,
             "a pointer read with va_arg is only borrowed for the call: pass it as a named "
             "parameter with a lifetime to keep it");
      return;
    }
    if (L.param >= 0) {
      if (L.lt != s_static && !lt_in(allowed, L.lt) &&
          !(L.lt == F->T->s_region && region_outlives_any(F, allowed)) &&
          !(ret && arg_outlives_any(F, L.lt, allowed))) {
        if (kept)
          kept_err(F, loc, "a borrow with lifetime ", lt_name(F->T, L.lt));
        else
          lt_mismatch(F, loc, kLt, L.lt, first);
        return;
      }
      continue;
    }
    if (L.place < 0)
      continue;
    int32_t root = p_root(F, L.place);
    bool viaDeref = p_depth(F, L.place) > 0 && p_proj(F, L.place, 0) == PK_DEREF;
    // into region memory, through a 'region pointer (&r->cells[i]): the
    // pointer's own (region) loans are in the set too
    if (viaDeref && through_region_ptr(F, L.place))
      continue;
    // through a shared borrow stored in a field or element: its loans are
    // in the set too (inherited)
    if (shared_base(F, L.place) >= 0)
      continue;
    if (!viaDeref && p_has_deref(F, L.place)) {
      // A reborrow through a borrowed pointer stored in a field or element
      // (*b.s): it points to what that pointer points to, not into the
      // local, and the pointer's own loans are in the set too.
      uint32_t k = 0;
      while (p_proj(F, L.place, k) != PK_DEREF)
        k++;
      struct ann pa = place_ann(F, p_prefix(F, L.place, k));
      if (ann_borrow(&pa) || (defer && ann_own(&pa)))
        continue;
    }
    struct ann ra = var_ann(F, root);
    if (defer && viaDeref && ann_own(&ra))
      continue;
    if (is_param(F, root)) {
      if (viaDeref && ann_borrow(&ra)) {
        // reborrow through a parameter: the lifetime of that parameter
        struct lendle_vars vars = F->vars;
        uint32_t pi = (uint32_t)ir_var(vars, root)->param;
        if (pi < self->np && i32s_get(&self->plt, pi) != s_static &&
            !lt_in(allowed, i32s_get(&self->plt, pi))) {
          if (kept)
            kept_err(F, loc, "a borrow with lifetime ", lt_name(F->T, i32s_get(&self->plt, pi)));
          else
            lt_mismatch(F, loc, kLt, i32s_get(&self->plt, pi), first);
          return;
        }
        continue;
      }
      if (viaDeref && ann_own(&ra)) {
        if (kept)
          kept_err(F, loc, "data owned by ", var_name(F, root));
        else
          err(F, loc, kOwned, 1, var_name(F, root), NULL);
        return;
      }
    }
    if (viaDeref && ann_borrow(&ra))
      continue; // its own loans are in the set too
    if (viaDeref && ann_own(&ra)) {
      if (kept)
        kept_err(F, loc, "data owned by ", var_name(F, root));
      else
        err(F, loc, kOwned, 1, var_name(F, root), NULL);
      return;
    }
    if (viaDeref)
      continue;
    if (kept ? kept_err(F, loc, "local variable ", place_name(F, L.place))
             : err(F, loc, kLocal, 1, place_name(F, L.place), NULL)) {
      struct lendle_vars vars = F->vars;
      note(F, ir_var(vars, root)->loc, LENDLE_N_DeclaredHere, 1, var_name(F, root));
    }
    return;
  }
}

lifetimes(r) static void check_return_loans(struct LT(fa, r) *F, const struct iset *ls,
                                            struct idlist allowed, lendle_loc loc, bool ret) {
  check_escape(F, ls, allowed, loc, ret ? ESC_RETURN : ESC_STORE);
}

// A borrow given to a ref(static) parameter, field or variable must live
// forever: a string literal, a global, or a 'static borrow passed in.
lifetimes(r) static void check_static(struct LT(fa, r) *F, const struct iset *ls, lendle_loc loc) {
  lendle_id s_static = F->T->s_static;
  check_escape(F, ls, idlist_one(&s_static), loc, ESC_STATIC);
}

// A pointer given to a callee that may keep it (enum keep; docs/core.md,
// "Calls lendle can't see"): what it carries (LS) must live for the whole
// program, as for a ref(static) parameter. VA: through the `...`.
lifetimes(r) static void check_kept(struct LT(fa, r) *F, const struct iset *ls, lendle_loc loc,
                                    lendle_id callee, bool va) {
  if (!F->reporting || !iset_size(ls))
    return;
  lendle_id s_static = F->T->s_static;
  F->kept_callee = callee;
  F->kept_va = va;
  check_escape(F, ls, idlist_one(&s_static), loc, ESC_KEPT);
}

// A borrow given to a ref(region) field or variable, or to a ref(region)
// parameter that is kept (the function returns no 'region' borrow, so the
// parameter isn't an arena it allocates from), must live as long as the
// region: region memory, a 'region or 'static borrow passed in, a string
// literal or a global. A local doesn't: it may be gone before the region
// is released (Rust: the local's lifetime doesn't outlive 'region).
// A place the caller can see (visible) can't take memory of a region
// opened in this function either: it is released first (Rust: the inner
// region doesn't outlive 'region).
lifetimes(r) static void check_region(struct LT(fa, r) *F, const struct iset *ls, lendle_loc loc,
                                      bool visible) {
  lendle_id s_region = F->T->s_region;
  check_escape(F, ls, idlist_one(&s_region), loc, visible ? ESC_REGION_OUT : ESC_REGION);
}

// The destination's lifetime is 'static or 'region: check what it gets.
lifetimes(r) static bool arena_ann(struct LT(fa, r) *F, const struct ann *a);

// The destination (annotation DA, if known) has lifetime 'static or
// 'region: check what it gets.
lifetimes(r) static void check_lt_dest(struct LT(fa, r) *F, lendle_id lt,
                                       const struct iset *ls, lendle_loc loc, bool visible,
                                       const struct LT(absval, r) *v, const struct ann *da) {
  if (!F->reporting)
    return;
  // an arena parameter itself (callers may pass a local one): the contract
  // doesn't let the body keep it, only what it allocates (h43)
  if (lt == F->T->s_region && v && v->has_place && !v->derived && p_depth(F, v->place) == 0 &&
      is_param(F, p_root(F, v->place)) &&
      arena_param(F, F->self, ir_var(F->vars, p_root(F, v->place))->param)) {
    err(F, loc, LENDLE_D_RegionArenaKept, 1, var_name(F, p_root(F, v->place)), NULL);
    return;
  }
  // ...nor anything in it: a field's address, an array field, what an
  // owned field points to (h62). Callers may pass a local arena, so
  // memory inside it is the caller's, not region memory. What is
  // allocated from it (a 'region result of a call given it) is.
  if (lt == F->T->s_region) {
    int32_t ar = arena_interior(F, ls);
    if (ar >= 0) {
      err(F, loc, LENDLE_D_RegionArenaKept, 1, var_name(F, ar), NULL);
      return;
    }
    // An arena kept in a local or a local struct's field (a context
    // holding `ctx.arena = &a`): as for an arena parameter, a local arena
    // is fine. The destination borrows it like any borrow, and what is
    // allocated from it borrows it too (the region memory a struct holding
    // it gets is tied to its loans: call_region_arenas), so neither can
    // outlive it (f21). Where the caller can see it, it is region memory
    // as before.
    if (da && !visible && arena_ann(F, da))
      return;
  }
  if (lt == F->T->s_static)
    check_static(F, ls, loc);
  else if (lt == F->T->s_region)
    check_region(F, ls, loc, visible);
}

// The callee returns a 'region borrow (or a struct holding one): its
// 'region parameters are the arena the result is allocated from, so the
// result borrows them, rather than parameters it keeps.
lifetimes(r) static bool region_result(const struct LT(fa, r) *F, const struct LT(sig, r) *s) {
  if (s->rlt == F->T->s_region)
    return true;
  for (uint32_t j = 0; j < s->rargs.n; j++)
    if (idlist_get(&s->rargs, j) == F->T->s_region)
      return true;
  return false;
}

// Parameter I is an arena: a 'region borrow of a struct that holds no
// region memory itself (struct arena *ref(region) a), which is what region
// memory is allocated from rather than region memory. Callers may pass a
// local one (what is allocated from it borrows it), and the body may not
// keep it. A 'region borrow of anything else (a string, a struct with
// 'region fields) is region memory, which callers must pass and the body
// may keep (h43, cgull's cg_fetch_new).
lifetimes(r) static bool arena_param(struct LT(fa, r) *F, const struct LT(sig, r) *s, int32_t i) {
  if (i < 0 || (uint32_t)i >= s->np)
    return false;
  const struct ann *a = anns_ref(&s->params, i);
  return ann_borrow(a) && i32s_get(&s->plt, i) == F->T->s_region && a->rec >= 0 && !a->is_array &&
         !rec_reaches_region(F, a->rec);
}

// A field or local that holds an arena: `const struct arena *ref(region)`
// (as arena_param).
lifetimes(r) static bool arena_ann(struct LT(fa, r) *F, const struct ann *a) {
  return ann_borrow(a) && a->lt == F->T->s_region && a->rec >= 0 && !a->is_array &&
         !a->fn_ptr && !rec_reaches_region(F, a->rec);
}

// Record REC (or a struct in it by value) has a field that holds an arena.
lifetimes(r) static bool rec_has_arena(struct LT(fa, r) *F, lendle_id rec, uint32_t depth) {
  const struct lendle_record *R = ir_record(F->tu->records, rec);
  if (!R->has_def || depth > FIELD_DEPTH)
    return false;
  for (uint32_t i = 0; i < R->fields.n; i++) {
    struct ann fa = type_ann(F, ir_field(F->tu->fields, ir_id(R->fields, i))->type);
    if (arena_ann(F, &fa))
      return true;
    if (!fa.is_ptr && !fa.is_array && fa.rec >= 0 && rec_has_arena(F, fa.rec, depth + 1))
      return true;
  }
  return false;
}

// The loans in LS of arenas (places of a struct type that holds no region
// memory): what a struct holding an arena borrows it by.
lifetimes(r) static const struct iset *ref(r) arena_loans(struct LT(fa, r) *F,
                                                          const struct iset *ref(r) ls) {
  const struct iset *out = NULL;
  for (uint32_t i = 0; i < iset_size(ls); i++) {
    struct loan L = loans_get(&F->loans, iset_get(ls, i));
    if (L.place < 0)
      continue;
    struct ann la = place_ann(F, L.place);
    if (!la.is_ptr && !la.is_array && la.rec >= 0 && !rec_reaches_region(F, la.rec))
      out = iset_add(F->A, out, iset_get(ls, i));
  }
  return out;
}

// s without loans of the caller's region (BASE_REGION). Read from a field
// of a parameter that reaches no region memory: inner loans are by
// variable, and a call that may fill the parameter's 'region fields adds
// the caller's region to all of them (h42), not to this field.
lifetimes(r) static const struct iset *ref(r) drop_base_region(const struct LT(fa, r) *F,
                                                               const struct iset *ref(r) s) {
  const struct iset *out = s;
  for (uint32_t i = 0; i < iset_size(s); i++)
    if (loans_ref(&F->loans, iset_get(s, i))->param == BASE_REGION) {
      out = NULL;
      for (uint32_t k = 0; k < iset_size(s); k++)
        if (loans_ref(&F->loans, iset_get(s, k))->param != BASE_REGION)
          out = iset_add(F->A, out, iset_get(s, k));
      break;
    }
  return out;
}

// s without parameter v's region placeholder.
lifetimes(r) static const struct iset *ref(r) drop_placeholder(const struct LT(fa, r) *F,
                                                               const struct iset *ref(r) s,
                                                               int32_t v) {
  for (uint32_t i = 0; i < iset_size(s); i++) {
    struct loan L = loans_get(&F->loans, iset_get(s, i));
    if (L.param == v && L.lt == F->T->s_region) {
      if (iset_size(s) == 1)
        return NULL;
      struct iset *r = iset_new(F->A, iset_size(s) - 1);
      uint32_t m = 0;
      for (uint32_t k = 0; k < iset_size(s); k++)
        if (k != i)
          *iset_at(r, m++) = iset_get(s, k);
      return r;
    }
  }
  return s;
}

// Loans a borrow field read out of a struct may carry. Parameter loans
// carry a lifetime name; keep only those that match the lifetime the
// struct instance gives this field.
lifetimes(r) static const struct iset *ref(r) field_loans(struct LT(fa, r) *F,
                                                          const struct LT(state, r) *S,
                                                          int32_t p, const struct ann *a) {
  const struct iset *all = vm_get(&S->inner, p_root(F, p));
  uint32_t n = p_depth(F, p);
  if (ann_borrow(a) && a->lt == F->T->s_region) {
    // (a local struct that holds an arena: its region memory may be
    // allocated from it, f21)
    struct ann ra = var_ann(F, p_root(F, p));
    if (!ra.is_ptr && !ra.is_array && ra.rec >= 0 && !is_param(F, p_root(F, p)) &&
        rec_has_arena(F, ra.rec, 0))
      return iset_union(F->A, region_loans(F, all), arena_loans(F, all));
    return region_loans(F, all);
  }
  if (!ann_borrow(a) || places_ref(&F->places, p)->pk != PK_FIELD)
    return all;
  int32_t f = places_ref(&F->places, p)->field;
  struct lendle_list declared = ir_record(F->tu->records, ir_field(F->tu->fields, f)->rec)->lts;
  uint32_t k = 0;
  while (k < declared.n && ir_id(declared, k) != a->lt)
    k++;
  if (k == declared.n)
    return all;
  struct ann inst = place_ann(F, p_prefix(F, p, n - 1));
  if (k >= inst.args.n || ir_id(inst.args, k) == F->T->s_under)
    return all;
  lendle_id want = ir_id(inst.args, k);
  uint32_t m = 0;
  for (uint32_t i = 0; i < iset_size(all); i++) {
    struct loan L = loans_get(&F->loans, iset_get(all, i));
    if (L.param < 0 || L.lt == want)
      m++;
  }
  if (m == iset_size(all))
    return all;
  if (!m)
    return NULL;
  struct iset *r = iset_new(F->A, m);
  m = 0;
  for (uint32_t i = 0; i < iset_size(all); i++) {
    struct loan L = loans_get(&F->loans, iset_get(all, i));
    if (L.param < 0 || L.lt == want)
      *iset_at(r, m++) = iset_get(all, i);
  }
  return r;
}

// p->field = borrow (or p->a.b.field), where p is a borrowed parameter:
// the borrow ends up in the caller's struct, so it must have the field's
// lifetime there. *out = pointer, with out a borrowed parameter and *out
// unannotated: it must at least not point at this function's locals.
lifetimes(r) static void check_store_escape(struct LT(fa, r) *F, int32_t p,
                                            const struct ann *a,
                                            const struct iset *ref(r) outer,
                                            const struct LT(absval, r) *v, lendle_loc loc) {
  uint32_t n = p_depth(F, p);
  // (out[k] = x for an out-parameter's array of pointers too)
  if (n < 1 || (p_proj(F, p, 0) != PK_DEREF && (n > 1 || p_proj(F, p, 0) != PK_INDEX)))
    return;
  int32_t root = p_root(F, p);
  struct lendle_vars vars = F->vars;
  if (ir_var(vars, root)->param < 0 || !is_borrow_var(F, root))
    return;
  uint32_t i = (uint32_t)ir_var(vars, root)->param;
  const struct LT(sig, r) *self = F->self;
  if (i >= self->np)
    return;
  const struct iset *ls = iset_union(F->A, outer, v->inner);
  // *out = x, out a T *ref(a) *out (or an unannotated T ** with its own
  // elided lifetime): x must live for a, as with Rust's &mut &'a T.
  // ('static and 'region are checked by the caller, check_lt_dest.)
  lendle_id il = i32s_get(&self->ilt, i);
  if (n == 1 && a->is_ptr && !a->fn_ptr && il != LT_NONE && il != F->T->s_static &&
      il != F->T->s_region && (ann_borrow(a) || a->kind == LENDLE_PK_NONE)) {
    check_escape(F, outer, idlist_one(&il), loc, ESC_OUT);
    // (what the struct it points to holds: struct LT(view, a) *ref(b) *out)
    if (a->rec >= 0 && idlists_ref(&self->pargs, i)->n)
      check_return_loans(F, v->inner, *idlists_ref(&self->pargs, i), loc, false);
    return;
  }
  if (p_proj(F, p, 0) != PK_DEREF)
    return;
  if (n == 1) {
    // *out = owner, out a struct LT(view, a) *own *out: what the struct
    // holds must have the caller's lifetimes
    if (ann_own(a) && a->rec >= 0 && idlists_ref(&self->pargs, i)->n) {
      check_return_loans(F, v->inner, *idlists_ref(&self->pargs, i), loc, false);
      return;
    }
    // *out = a struct value (struct LT(view, a) *out): what it borrows
    // must have the lifetimes the caller's struct has
    if (a->rec >= 0 && !a->is_ptr && !a->is_array && idlists_ref(&self->pargs, i)->n) {
      check_return_loans(F, ls, *idlists_ref(&self->pargs, i), loc, false);
      return;
    }
    if (!a->is_ptr || a->kind != LENDLE_PK_NONE || a->fn_ptr)
      return;
    const struct iset *locals = NULL;
    for (uint32_t k = 0; k < iset_size(ls); k++) {
      struct loan L = loans_get(&F->loans, iset_get(ls, k));
      if (L.param < 0 && L.region < 0 && L.place >= 0 && !is_param(F, p_root(F, L.place)) &&
          !p_has_deref(F, L.place))
        locals = iset_add(F->A, locals, iset_get(ls, k));
    }
    check_return_loans(F, locals, (struct idlist){0}, loc, false);
    return;
  }
  if (!ann_borrow(a))
    return;
  // (*out)->p, with out a struct LT(view, a) **: the fields start one
  // dereference further in
  uint32_t base = n >= 3 && p_proj(F, p, 1) == PK_DEREF ? 2 : 1;
  // (an element of an array field, t->v[i] or *t->v, is in that field:
  // places are index-insensitive, so a store into one is a weak update of
  // the array, checked as a store into the field)
  for (uint32_t k = base; k < n; k++)
    if (p_proj(F, p, k) != PK_FIELD && p_proj(F, p, k) != PK_INDEX)
      return;
  // map the field's lifetime out through the structs that contain it:
  // w->v.p, with v a struct LT(view, a) in struct LT(wrap, a)
  lendle_id lt = a->lt;
  for (uint32_t d = n; d > base; d--) {
    int32_t fp = p_prefix(F, p, d);
    if (places_ref(&F->places, fp)->pk == PK_INDEX)
      continue; // an element has its array's lifetimes
    struct lendle_list declared =
        ir_record(F->tu->records, ir_field(F->tu->fields, places_ref(&F->places, fp)->field)->rec)
            ->lts;
    uint32_t k = 0;
    while (k < declared.n && ir_id(declared, k) != lt)
      k++;
    if (k == declared.n)
      return;
    if (d == base + 1) {
      if (k >= idlists_ref(&self->pargs, i)->n)
        return;
      lendle_id allowed = idlist_get(idlists_ref(&self->pargs, i), k);
      check_return_loans(F, ls, idlist_one(&allowed), loc, false);
      return;
    }
    struct ann inst = place_ann(F, p_prefix(F, p, d - 1));
    if (k >= inst.args.n)
      return;
    lt = ir_id(inst.args, k);
  }
}

// s without the loans of places reached through variable v's value.
lifetimes(r) static const struct iset *ref(r) kill_through(const struct LT(fa, r) *F,
                                                           const struct iset *ref(r) s, int32_t v) {
  uint32_t n = iset_size(s), keep = 0;
  for (uint32_t i = 0; i < n; i++)
    if (ivec_get(&F->lroot, iset_get(s, i)) != v)
      keep++;
  if (keep == n)
    return s;
  if (!keep)
    return NULL;
  struct iset *r = iset_new(F->A, keep);
  keep = 0;
  for (uint32_t i = 0; i < n; i++)
    if (ivec_get(&F->lroot, iset_get(s, i)) != v)
      *iset_at(r, keep++) = iset_get(s, i);
  return r;
}

// Variable v gets a new value: loans of what it used to point to (*v,
// v->f, v.p[i], ...) can't be reached through it any more, so they end
// here, as in Rust's NLL. What those loans depended on was inherited when
// they were made, so holders of them stay constrained.
lifetimes(r) static void kill_loans_through(struct LT(fa, r) *F,
                                            struct LT(state, r) *S, int32_t v) {
  struct LT(vmap, r) *mut(_) maps[2] = {&S->outer, &S->inner};
  for (int m = 0; m < 2; m++) {
    struct LT(vmap, r) *vm = maps[m];
    if (u8s_get(&F->holders_all, v)) {
      for (uint32_t i = 0; i < vm->n; i++)
        vmap_at(vm, i)->s = kill_through(F, vmap_ref(vm, i)->s, v);
      continue;
    }
    for (uint32_t k = 0; k < ivecs_ref(&F->holders, v)->n; k++) {
      int32_t d = ivec_get(ivecs_at(&F->holders, v), k);
      const struct iset *ls = vm_get(vm, d);
      if (iset_size(ls))
        vm_set(F->A, vm, d, kill_through(F, ls, v));
    }
  }
}

// Place p is memory the caller can see: reached through a parameter's
// pointer (directly, or through a local alias of it).
lifetimes(r) static bool visible_place(struct LT(fa, r) * F, const struct LT(state, r) * S,
                                       int32_t p) {
  for (int k = 0; k < 8 && p >= 0; k++) {
    if (is_param(F, p_root(F, p)) && p_depth(F, p) > 0 && p_proj(F, p, 0) == PK_DEREF)
      return true;
    int32_t t = alias_one(aliases(F, S, p));
    p = t != p ? t : -1;
  }
  return false;
}

// *out was set, for an out-only borrow out-parameter (T *ref(a) *uninit
// out), directly or through an exact local alias.
lifetimes(r) static void out_set(struct LT(fa, r) *F, struct LT(state, r) *S, int32_t p) {
  for (int k = 0; k < 2 && p >= 0; k++) {
    if (p_depth(F, p) == 1 && p_proj(F, p, 0) == PK_DEREF && borrow_out_only(F, p_root(F, p)))
      set_own(F, S, p, INIT, 0);
    int32_t t = alias_one(aliases(F, S, p));
    p = t != p ? t : -1;
  }
}

// Loans LS, stored through an alias into what variable ROOT holds, less
// those of ROOT's own storage. The pointer the store went through was
// itself a borrow of ROOT, so a loan of ROOT in what is stored is that
// borrow's own (an array of pointers keeps its elements' loans with the
// loans stored through them, in one set); a struct can't be made to
// borrow itself through a pointer to it while that pointer is in use,
// as the access checks see at the store.
lifetimes(r) static const struct iset *ref(r) drop_self_loans(struct LT(fa, r) *F,
                                                              const struct iset *ref(r) ls,
                                                              int32_t root) {
  uint32_t n = iset_size(ls), k = 0;
  for (uint32_t i = 0; i < n; i++)
    if (loans_ref(&F->loans, iset_get(ls, i))->place >= 0 &&
        p_root(F, loans_ref(&F->loans, iset_get(ls, i))->place) == root)
      k++;
  if (!k)
    return ls;
  struct iset *out = iset_new(F->A, n - k);
  uint32_t j = 0;
  for (uint32_t i = 0; i < n; i++)
    if (!(loans_ref(&F->loans, iset_get(ls, i))->place >= 0 &&
          p_root(F, loans_ref(&F->loans, iset_get(ls, i))->place) == root))
      *iset_at(out, j++) = iset_get(ls, i);
  return out;
}

// Store a value into place P (already checked).
// A loan that reaches the caller: a parameter's, or of memory behind one.
lifetimes(r) static bool caller_loan(const struct LT(fa, r) *F, int32_t l) {
  struct loan L = loans_get(&F->loans, l);
  return L.param >= 0 ||
         (L.place >= 0 && is_param(F, p_root(F, L.place)) && p_has_deref(F, L.place));
}

// A borrow (loans OUTER, and V's inner ones) stored at P, through a
// pointer whose target isn't known exactly, so that check_store_escape
// couldn't follow it to the caller's struct: a list cursor, a call's
// result kept in a local, `c ? x : &tmp`, a holder in a table, or a
// `void *` parameter cast to a struct (a callback's context). If that
// pointer may point into memory the caller can see (it holds a
// parameter's loan), what is stored must not be this function's: a
// local's address, or memory of a region opened here (k10; fail closed:
// the store is checked as if it were made through the parameter, minus
// the lifetime the inexact path loses).
lifetimes(r) static void check_store_inexact(struct LT(fa, r) *F, const struct LT(state, r) *S,
                                             int32_t p, const struct ann *a,
                                             const struct iset *ref(r) outer,
                                             const struct LT(absval, r) *v, lendle_loc loc) {
  if (!F->reporting || !p_has_deref(F, p))
    return;
  // as check_store_escape: a borrow field or element, or *y = x with y a
  // plain T ** (then only the address of a local is refused)
  bool plain = !ann_borrow(a);
  if (plain && !(a->kind == LENDLE_PK_NONE && p_depth(F, p) == 1))
    return;
  const struct iset *ls = iset_union(F->A, outer, v->inner);
  if (!iset_size(ls))
    return;
  uint32_t n = p_depth(F, p), k = 0;
  while (k < n && p_proj(F, p, k) != PK_DEREF)
    k++;
  int32_t root = p_root(F, p);
  bool visible = false;
  if (k == 0 && is_param(F, root)) {
    // through the parameter itself: checked as such, unless it is a
    // void * (no field lifetimes to hold the store to)
    lendle_id t = ir_var(F->vars, root)->type;
    const struct lendle_type *ty = t >= 0 ? ir_type(F->tu->types, t) : NULL;
    if (!ty || !ty->is_ptr || ty->pointee < 0 || !ir_type(F->tu->types, ty->pointee)->is_void)
      return;
    visible = true;
  } else {
    if (alias_one(aliases(F, S, p)) >= 0 || visible_place(F, S, p))
      return; // known exactly: checked where it leads
    const struct iset *hl = vm_get(k == 0 ? &S->outer : &S->inner, root);
    for (uint32_t i = 0; i < iset_size(hl) && !visible; i++)
      visible = caller_loan(F, iset_get(hl, i));
  }
  if (!visible)
    return;
  const struct iset *mine = NULL;
  for (uint32_t i = 0; i < iset_size(ls); i++) {
    struct loan L = loans_get(&F->loans, iset_get(ls, i));
    if (L.param < 0 && !(L.place >= 0 && is_param(F, p_root(F, L.place))) &&
        !(plain && (L.region >= 0 || L.place < 0 || p_has_deref(F, L.place))))
      mine = iset_add(F->A, mine, iset_get(ls, i));
  }
  check_escape(F, mine, (struct idlist){0}, loc, ESC_STORE);
}

// The lifetime field place P's declared lifetime LT stands for, through
// the struct types that contain it (w->v.p, v a struct LT(view, a) in a
// struct LT(wrap, static)): the type arguments of the struct reached.
lifetimes(r) static lendle_id mapped_field_lt(struct LT(fa, r) *F, int32_t p, lendle_id lt) {
  for (int32_t q = p; q >= 0 && places_ref(&F->places, q)->depth > 0;
       q = places_ref(&F->places, q)->parent) {
    if (places_ref(&F->places, q)->pk == PK_INDEX)
      continue;
    if (places_ref(&F->places, q)->pk != PK_FIELD || places_ref(&F->places, q)->field < 0)
      return lt;
    struct lendle_list declared =
        ir_record(F->tu->records, ir_field(F->tu->fields, places_ref(&F->places, q)->field)->rec)
            ->lts;
    uint32_t k = 0;
    while (k < declared.n && ir_id(declared, k) != lt)
      k++;
    if (k == declared.n)
      return lt;
    struct ann inst = place_ann(F, places_ref(&F->places, q)->parent);
    if (k >= inst.args.n)
      return lt;
    lt = ir_id(inst.args, k);
  }
  return lt;
}

// A put-back through a pointer that may point to several places
// (`*slot = e->next` after `e = *slot`, with slot walked along a chain,
// f29): an owner moved out through this same spelling while the pointer
// named it exactly, and the pointer unchanged since (ownent.via), is the
// one the store puts back. (On an earlier visit of a loop the pointer
// named one place; the visits join to "it, or another place".)
lifetimes(r) static void put_back_taken(struct LT(fa, r) *F, struct LT(state, r) *S, int32_t p,
                                        uint8_t nb) {
  if (!F->any_via)
    return;
  for (uint32_t i = 0; i < S->owned.n; i++) {
    struct ownent o = ownvec_get(&S->owned, i);
    if (o.via != p || !(o.bits & (MOVED | FREED)) || ord_place(F, o.ord) == p)
      continue;
    // (an element of many: refilled as by any store into it, set_own1)
    ownvec_at(&S->owned, i)->bits = places_ref(&F->places, ord_place(F, o.ord))->loose
                             ? (uint8_t)((o.bits & ~(MOVED | FREED | UNINIT)) | nb)
                             : (uint8_t)((o.bits & VALID) | nb);
    ownvec_at(&S->owned, i)->where = 0;
    ownvec_at(&S->owned, i)->via = -1;
  }
}

// Pointer variable v changed (re-pointed, or gone): what was moved out
// through it is no longer put back through it.
lifetimes(r) static void via_forget(struct LT(fa, r) *F, struct LT(state, r) *S, int32_t v) {
  if (!F->any_via)
    return;
  for (uint32_t i = 0; i < S->owned.n; i++)
    if (ownvec_ref(&S->owned, i)->via >= 0 && p_root(F, ownvec_ref(&S->owned, i)->via) == v)
      ownvec_at(&S->owned, i)->via = -1;
}

// The alias entry of place k changed: if it is a variable, as via_forget.
lifetimes(r) static void via_changed(struct LT(fa, r) *F, struct LT(state, r) *S, int32_t k) {
  if (F->any_via && k >= 0 && p_depth(F, k) == 0)
    via_forget(F, S, k);
}

lifetimes(r) static void store(struct LT(fa, r) *F, struct LT(state, r) *S,
                               int32_t p, const struct ann *a,
                               const struct LT(absval, r) *v, int32_t site, lendle_loc loc) {
  int32_t root = p_root(F, p);
  // (a pointer variable stored into, by name or through an exact alias)
  via_changed(F, S, p);
  via_changed(F, S, canon(F, S, p));
  // Memory reached through a raw pointer (unsafe code): not tracked. An
  // owner stored there leaves this function's hands; a borrow stored
  // there is kept by nothing lendle sees (docs/core.md, "Raw pointers").
  if (places_ref(&F->places, p)->rawd) {
    if (ann_own(a) && !a->is_array) {
      struct dest d = {DEST_PLACE, p};
      flow_own(F, S, v, d, loc);
    } else if (struct_owns(F, a))
      move_struct(F, S, v, -1, a->rec, loc);
    return;
  }
  // A raw pointer stored: no loan, no move, no alias (an owner copied
  // into one stays owned where it was).
  if (ann_raw(a) && !a->is_array) {
    same_forget(F, S, p);
    if (p_depth(F, p) == 0) {
      lset(F, &S->outer, root, NULL);
      lset(F, &S->inner, root, NULL);
      vm_erase(&S->stl, root);
      vm_erase(&S->marks, root);
      vm_erase(&S->status, root);
      vm_erase(&S->okv, root);
      vm_erase(&S->alias, root);
      via_changed(F, S, root);
      vm_erase(&S->same, root);
    } else
      alias_forget_at(F, S, p);
    if (v->own_temp)
      err(F, loc, LENDLE_D_OwnTempDiscarded, 1, callee_name(F, v->callee, ""), NULL);
    return;
  }
  // p = p (p = strcat(strcpy(p, a), b)): nothing changes hands
  if (ann_own(a) && !a->is_array && v->has_place && !v->derived && v->arm_a < 0 &&
      v->place == p)
    return;
  same_forget(F, S, p);
  // a write through it, or a new value: what it points to isn't known to
  // be zero any more
  if (p_depth(F, p) > 0 || !ann_own(a))
    ivec_erase_sorted(&S->zeroed, root);
  if (ann_own(a) && !a->is_array) {
    struct owninfo old = lookup_own(F, S, p);
    // (an element of many may be one that holds nothing: index-insensitive)
    if ((old.bits & INIT) && !loose_at(F, S, p) &&
        err(F, loc, LENDLE_D_Overwrite, 1, place_name(F, p), NULL) &&
        old.ver && old.where)
      note(F, old.where, LENDLE_N_Info, 1,
           "it still holds its old value when this call fails (p = realloc(p, n) leaks)");
    struct dest d = {DEST_PLACE, p};
    uint8_t nb = flow_own(F, S, v, d, loc);
    erase_sub(F, S, p);
    set_own(F, S, p, nb, 0);
    set_own_aliases(F, S, p, nb, 0);
    if (old.bits & (MOVED | FREED))
      put_back_taken(F, S, p, nb);
    if (p_depth(F, p) == 0) {
      mem_forget(S, root);
      if (v->fresh)
        ivec_insert_sorted(F->A, &S->fresh, root);
      if (v->zeroed)
        ivec_insert_sorted(F->A, &S->zeroed, root);
      // calloc: the owned fields it points to are null
      if (v->zeroed && a->rec >= 0)
        set_fields(F, S, p_deref(F, p), a->rec, NUL, 0, 0, false);
    }
  }
  if (struct_owns(F, a))
    move_struct(F, S, v, p, a->rec, loc);
  const struct iset *outer = NULL;
  if (ann_borrow(a)) {
    outer = flow_borrow(F, S, v, a->kind == LENDLE_PK_MUT, site, loc, NULL);
  } else if (a->is_ptr && a->kind == LENDLE_PK_NONE && !a->fn_ptr && p_depth(F, p) > 0 &&
             !v->own_temp) {
    // An unannotated pointer in memory (an element of a local array, *pp,
    // a field of a system struct) borrows what is stored in it, so that
    // can't be freed or go out of scope while it's held. The borrow is
    // shared: such tables often hold several pointers into one buffer.
    // (A fresh owned pointer stored there is taken as given away, as
    // before: one pointer level is tracked.)
    if (!a->pointee_const && v->has_place && v->ann.is_ptr && v->ann.kind == LENDLE_PK_REF)
      err(F, loc, LENDLE_D_MutFromRef, 1, place_name(F, v->place), NULL);
    outer = flow_borrow(F, S, v, false, site, loc, NULL);
  } else if (!ann_own(a) && (a->is_ptr || a->rec >= 0 || a->is_array)) {
    outer = v->outer;
  }
  check_store_escape(F, p, a, outer, v, loc);
  out_set(F, S, p);
  {
    // ...and through a local alias of the parameter (w = out; w->p = x,
    // or pp = &out->p; *pp = x)
    int32_t t = canon(F, S, p);
    if (t >= 0 && t != p) {
      struct ann ta = place_ann(F, t);
      check_store_escape(F, t, &ta, outer, v, loc);
    }
  }
  if (a->is_ptr && !ann_own(a) && !a->fn_ptr)
    check_store_inexact(F, S, p, a, outer, v, loc);
  if (ann_borrow(a)) {
    bool vis = visible_place(F, S, p);
    check_lt_dest(F, a->lt, iset_union(F->A, outer, v->inner), loc, vis, v, a);
    // a field of a struct whose type gives its lifetime as 'static or
    // 'region (struct LT(hold, static) *x = mystery(); x->h = &u): checked
    // as such (where the caller can see it, check_store_escape does)
    lendle_id ml = vis ? a->lt : mapped_field_lt(F, p, a->lt);
    if (ml != a->lt && (ml == F->T->s_static || ml == F->T->s_region))
      check_lt_dest(F, ml, iset_union(F->A, outer, v->inner), loc, vis, v, a);
  }
  // *p = x, a struct whose 'region fields hold memory of a region opened
  // here, or an owner of one (t->boss = p, *out = p: h44)
  else if (F->reporting && (!a->is_ptr || ann_own(a)) && !a->is_array && reaches_region(F, a) &&
           visible_place(F, S, p))
    check_region(F, region_loans(F, v->inner), loc, true);
  if (p_depth(F, p) == 0 && !a->is_array) {
    if (!a->is_ptr && a->rec >= 0) {
      // a struct copied in: its pointers point where the source's do
      alias_forget_below(F, S, p);
      if (v->has_place && !v->derived && v->arm_a < 0)
        alias_copy(F, S, v->place, p);
    }
    const struct iset *inner = v->inner;
    if (u8s_get(&F->deref_loans, root)) {
      kill_loans_through(F, S, root);
      outer = kill_through(F, outer, root);
      inner = kill_through(F, inner, root);
    }
    lset(F, &S->outer, root, outer);
    lset(F, &S->inner, root, inner);
    vm_erase(&S->stl, root);
    vm_set(F->A, &S->marks, root, v->marks);
    // a status, and what it would mean returned (not for a variable
    // whose address is taken: it may change behind the analysis's back)
    if (v->status && !ir_var(F->vars, root)->addr_taken &&
        (u8s_get(&F->stvar, root) || iset_size(v->status) != 1 ||
         !is_konst(iset_get(v->status, 0))))
      vm_set(F->A, &S->status, root, v->status);
    else
      vm_erase(&S->status, root);
    if (v->okc && !ir_var(F->vars, root)->addr_taken)
      vm_set(F->A, &S->okv, root, iset_one(F->A, v->okc));
    else
      vm_erase(&S->okv, root);
    if (is_borrow_var(F, root)) {
      // a borrow pointed elsewhere: what was known about the fields it
      // reached is about the old target (a cursor moving along a list),
      // and what was moved out through it must have been put back
      check_moved_through(F, S, root, loc);
      erase_sub(F, S, root);
      if (tracks_alias(F, root)) {
        via_changed(F, S, root);
        vm_set(F->A, &S->alias, root, alias_targets(F, S, v, root));
      }
      // cur = p: a test of cur is a test of p
      vm_erase(&S->same, root);
      if (v->has_place && !v->derived && v->arm_a < 0 && v->ann.is_ptr && ann_own(&v->ann) &&
          p_root(F, v->place) != root)
        vm_set(F->A, &S->same, root, iset_one(F->A, v->place));
    } else if (ann_own(a) && !a->is_array) {
      // n = l->head moved the owner into n: until either changes, a test
      // of n is a test of what l->head held, so on the null side there was
      // nothing to move and l->head is still NULL (f23: take, then test)
      vm_erase(&S->same, root);
      if (v->has_place && !v->derived && v->arm_a < 0 && ann_own(&v->ann) &&
          p_depth(F, v->place) > 0 && p_root(F, v->place) != root)
        vm_set(F->A, &S->same, root, iset_one(F->A, v->place));
    }
  } else {
    if (a->is_ptr && !ann_own(a) && !a->is_array && !a->fn_ptr) {
      // a pointer in memory pointed elsewhere, as for a borrow variable
      // above: what was moved out through it must have been put back,
      // what was known below it was about the old target, and it is an
      // alias of the new one
      const struct iset *ts = targets(F, S, v);
      check_moved_through(F, S, p, loc);
      erase_sub(F, S, p);
      alias_store(F, S, p, ts, false);
    } else if (!a->is_ptr && (a->rec >= 0 || a->is_array)) {
      // a struct (or array) copied in: its pointers point where the
      // source's do
      alias_forget_below(F, S, p);
      alias_forget_below(F, S, canon(F, S, p));
      if (!precise_key(F, S, canon(F, S, p)))
        alias_forget_like(F, S, PK_ROOT, -1); // (it may be any struct's)
      else if (v->has_place && !v->derived && v->arm_a < 0)
        alias_copy(F, S, v->place, p);
    }
    // *p = x, p a ref(return) out-parameter T **p: what p points to is
    // that one pointer, so its old value is gone (it may have pointed into
    // a buffer that is about to change), except the caller's placeholder
    if (p == p_deref(F, root) && a->is_ptr && is_retout(F, root) && !u8s_get(&F->repointed, root)) {
      const struct iset *old = vm_get(&S->inner, root), *keep = iset_union(F->A, outer, v->inner);
      for (uint32_t k = 0; k < iset_size(old); k++)
        if (loans_ref(&F->loans, iset_get(old, k))->param == root)
          keep = iset_add(F->A, keep, iset_get(old, k));
      lset(F, &S->inner, root, keep);
    } else {
      lunion(F, &S->inner, root, outer);
      lunion(F, &S->inner, root, v->inner);
    }
    // a borrow stored through a local alias lives in what it points to
    const struct iset *as = aliases(F, S, p);
    for (uint32_t i = 0; i < iset_size(as); i++) {
      int32_t t = iset_get(as, i);
      if (t == ALIAS_UNKNOWN)
        continue;
      bool top = p_depth(F, t) == 0;
      lunion(F, top ? &S->outer : &S->inner, p_root(F, t), drop_self_loans(F, outer, p_root(F, t)));
      lunion(F, &S->inner, p_root(F, t), drop_self_loans(F, v->inner, p_root(F, t)));
      if (top)
        vm_erase(&S->stl, p_root(F, t));
    }
    // ...and through a borrow from somewhere else (a call's result), in
    // the locals it mutably borrows: h = slot(&r, 0); h->p = tmp; puts
    // tmp's loan in r, as the lifetime the two share would in Rust
    if (alias_one(as) < 0 && p_depth(F, p) > 0 && p_proj(F, p, 0) == PK_DEREF &&
        is_borrow_var(F, root) && (iset_size(outer) || iset_size(v->inner))) {
      const struct iset *ls = vm_get(&S->outer, root);
      for (uint32_t i = 0; i < iset_size(ls); i++) {
        struct loan L = loans_get(&F->loans, iset_get(ls, i));
        if (L.mut && L.place >= 0 && L.param < 0 && L.region < 0 && p_root(F, L.place) != root) {
          lunion(F, &S->inner, p_root(F, L.place), outer);
          lunion(F, &S->inner, p_root(F, L.place), v->inner);
        }
      }
    }
  }
}

// ---------------------------------------------------------------------------
// Transfer functions

lifetimes(r) static struct LT(absval, r) read_place(struct LT(fa, r) *F,
                                                    struct LT(state, r) *S, int32_t e) {
  struct lendle_nodes nodes = F->nodes;
  const struct lendle_node *n = ir_node(nodes, e);
  struct LT(absval, r) v = av_unknown();
  int32_t sub = n->a;
  int32_t p = place_of(F, S, sub);
  struct ann a = lval_ann(F, sub, p);
  v.ann = a;
  if (p < 0) {
    struct LT(absval, r) b = val(F, sub);
    v.k = ann_own(&a) ? V_OWN : ann_borrow(&a) ? V_BORROW : a.is_ptr ? V_RAW : V_SCALAR;
    v.untracked = untracked_why(F, sub, false);
    if (!v.untracked)
      v.untracked = UT_OTHER;
    v.outer = b.inner;
    if (b.own_temp && ir_node(nodes, sub)->kind == LENDLE_N_MEMBER) {
      v.own_temp = true; // f().owned_field
      v.callee = b.callee;
      v.untracked = UT_NONE;
    }
    // an owned or unannotated pointer read out of temporary storage
    // points into what the storage's base borrows (cself(b)->data)
    if (a.is_ptr && !ann_borrow(&a) && storage_node(ir_node(nodes, sub)))
      v.outer = iset_union(F->A, v.outer, b.outer);
    if (!a.is_ptr && a.rec < 0 && !a.is_array)
      v.outer = NULL;
    if (ann_raw(&a) && !a.is_array) {
      v.outer = v.inner = NULL; // (a raw pointer carries no loan)
      v.rawp = true;
    }
    return v;
  }
  bool free_arg = n->free_sig >= 0 && (sigs_ref(F->sigs, n->free_sig)->builtin == B_FREE ||
                                       sigs_ref(F->sigs, n->free_sig)->builtin == B_REALLOC);
  own_use(F, S, p, n->loc, true, free_arg);
  // A pointer is read to be dereferenced, moved or borrowed from; the
  // consumer checks that deeper access, so the read itself is shallow.
  access(F, S, p, (n->flags & LENDLE_F_DEREF_BASE) || a.is_ptr ? A_READSHALLOW : A_READ, n->loc,
         -1);
  v.has_place = true;
  v.place = p;
  if (ann_own(&a) && (n->flags2 & LENDLE_F2_YIELD) && p_depth(F, p) == 0) {
    // ({ T *own t = ...; t; }): t ends here, its owner goes on as the
    // statement expression's value, a temporary (f20)
    v.k = V_OWN;
    v.bits = lookup_own(F, S, p).bits;
    if (!(v.bits & (MOVED | FREED | UNINIT))) {
      do_move(F, S, p, n->loc, false);
      v.has_place = false;
      v.place = -1;
      v.own_temp = !(v.bits == NUL);
      v.callee = CALLEE_NONE;
      if (v.bits == NUL)
        v.k = V_NULL;
    }
  } else if (ann_own(&a)) {
    v.k = V_OWN;
    v.bits = lookup_own(F, S, p).bits;
  } else if (ann_borrow(&a))
    v.k = V_BORROW;
  else if (a.is_ptr)
    v.k = V_RAW;
  else
    v.k = V_SCALAR;
  int32_t root = p_root(F, p);
  if (p_depth(F, p) == 0) {
    v.outer = vm_get(&S->outer, root);
    v.inner = vm_get(&S->inner, root);
    v.marks = vm_get(&S->marks, root);
    v.status = vm_get(&S->status, root);
    const struct iset *ok = vm_get(&S->okv, root);
    if (iset_size(ok) == 1)
      v.okc = (uint8_t)iset_get(ok, 0);
    v.inner_owner = root;
  } else {
    v.outer = field_loans(F, S, p, &a);
    v.inner = vm_get(&S->inner, root);
    // region memory only holds region memory (or 'static)
    if (ann_borrow(&a) && a.lt == F->T->s_region)
      v.inner = v.outer;
    // a parameter's region placeholder is what its 'region fields hold,
    // and what reaches them: not a field with another lifetime, or one
    // that reaches no region memory
    else if (is_param(F, root) && !reaches_region(F, &a)) {
      v.outer = drop_base_region(F, drop_placeholder(F, v.outer, root));
      v.inner = drop_base_region(F, drop_placeholder(F, v.inner, root));
    }
    v.inner_owner = root;
    // A pointer read out of an arena parameter (cfg->motd): what it points
    // to belongs to the arena's owner, not the region, so it borrows the
    // field it was read from (h62). ('region fields hold region memory.)
    if (a.is_ptr && !(ann_borrow(&a) && a.lt == F->T->s_region) && is_param(F, root) &&
        p_proj(F, p, 0) == PK_DEREF && arena_param(F, F->self, ir_var(F->vars, root)->param))
      v.outer = iset_add(F->A, v.outer, mk_loan(F, e, n->loc, p, false));
    // A mut pointer read through a borrow is a reborrow and can't outlive
    // it. A shared one is copied out with its own lifetime.
    // (Region memory isn't borrowed exclusively: a mut(region) pointer is
    // copied out with the region's lifetime.)
    if (a.is_ptr && a.kind == LENDLE_PK_MUT && a.lt != F->T->s_region &&
        p_proj(F, p, 0) == PK_DEREF && is_borrow_var(F, root))
      v.outer = iset_union(F->A, v.outer, vm_get(&S->outer, root));
  }
  if ((!a.is_ptr && a.rec < 0 && !a.is_array) || (ann_raw(&a) && !a.is_array)) {
    v.outer = NULL; // plain scalars (and raw pointers) carry no loans
    v.inner = NULL;
  }
  v.rawp = ann_raw(&a) && !a.is_array;
  return v;
}

// The owned result of a call that out-parameters borrow from (result loan
// RL, ref(return)) is now held by place P: what borrowed "the result"
// borrows what P points to, so freeing, moving or reallocating P while
// they are in use is an error, as for any borrow of it.
lifetimes(r) static void res_bind(struct LT(fa, r) *F, struct LT(state, r) *S, int32_t rl,
                                  int32_t p) {
  struct loan R = loans_get(&F->loans, rl);
  int32_t nl = mk_loan(F, -0x100000 - rl, R.loc, p_deref(F, p), R.mut);
  for (int m = 0; m < 2; m++) {
    struct LT(vmap, r) *vm = m ? &S->inner : &S->outer;
    for (uint32_t k = 0; k < vm->n; k++) {
      const struct iset *ls = vmap_ref(vm, k)->s;
      if (!iset_has(ls, rl))
        continue;
      const struct iset *out = iset_one(F->A, nl);
      for (uint32_t j = 0; j < iset_size(ls); j++)
        if (iset_get(ls, j) != rl)
          out = iset_add(F->A, out, iset_get(ls, j));
      note_holders(F, vmap_ref(vm, k)->var, out);
      vmap_at(vm, k)->s = out;
    }
  }
}

lifetimes(r) static struct LT(absval, r) assign(struct LT(fa, r) *F,
                                                struct LT(state, r) *S, int32_t e) {
  struct lendle_nodes nodes = F->nodes;
  const struct lendle_node *n = ir_node(nodes, e);
  struct LT(absval, r) v = val(F, n->b);
  int32_t p = place_of(F, S, n->a);
  if (p < 0) {
    // *(char *)memchr(s, c, n) = x, strchr(s, c)[0] = x with s shared
    const struct lendle_node *t = ir_node(nodes, n->a);
    if (F->reporting && storage_node(t) && !(t->kind == LENDLE_N_MEMBER && t->op == 0) &&
        shared_source(F, t->a)) {
      int32_t c = t->a;
      while (
          c >= 0 && ir_node(nodes, c)->kind != LENDLE_N_CALL &&
          (ir_node(nodes, c)->kind == LENDLE_N_ICAST || ir_node(nodes, c)->kind == LENDLE_N_ECAST ||
           ir_node(nodes, c)->kind == LENDLE_N_FULL || ir_node(nodes, c)->kind == LENDLE_N_BINARY))
        c = ir_node(nodes, c)->a;
      struct LT(sbuf, r) b = {NULL, 0, 0};
      sb_add(F->A, &b, "*");
      sb_add(F->A, &b,
             c >= 0 && ir_node(nodes, c)->kind == LENDLE_N_CALL && ir_node(nodes, c)->sig >= 0
                 ? ir_str(F->tu->strs, sigs_ref(F->sigs, ir_node(nodes, c)->sig)->name)
                 : "");
      sb_add(F->A, &b, "(...)");
      err(F, n->loc, LENDLE_D_AssignThroughRef, 1, b.s, NULL);
    }
    // *slot(t) = x: through a pointer a call returned, into what it
    // points to, which holds borrows of the loans its pointee lifetime
    // took in (sig->rilt). Into the caller's memory (a parameter's loans
    // among them), x must live as long as those lifetimes, as a store into
    // the parameter's field would.
    if (F->reporting && storage_node(t) && !(t->kind == LENDLE_N_MEMBER && t->op == 0)) {
      struct LT(absval, r) bv = val(F, t->a);
      struct LT(ivec, r) allowed = {NULL, 0, 0};
      ivec_reserve(F->A, &allowed, iset_size(bv.inner) + 1);
      for (uint32_t k = 0; k < iset_size(bv.inner); k++) {
        struct loan L = loans_get(&F->loans, iset_get(bv.inner, k));
        if (L.param >= 0 && L.lt != F->T->s_static && L.lt != F->T->s_region &&
            !lt_in(idlist_ivec(&allowed), L.lt))
          ivec_push(F->A, &allowed, L.lt);
      }
      if (allowed.n) {
        struct ann da = node_ann(F, n->a);
        const struct iset *ls =
            da.is_ptr ? flow_borrow(F, S, &v, da.kind == LENDLE_PK_MUT, e, n->loc, NULL) : v.outer;
        check_return_loans(F, iset_union(F->A, ls, v.inner), idlist_ivec(&allowed), n->loc, false);
      }
    }
    // a global (or memory a call returned) with a 'static or 'region
    // annotation: the caller can see it
    struct ann ga = node_ann(F, n->a);
    // a pointer (or a struct) stored where no place names it: any field
    // or element entry of that shape may be the one written
    if (ga.is_ptr && !ga.is_array && t->kind == LENDLE_N_MEMBER && t->field >= 0)
      alias_forget_like(F, S, PK_FIELD, t->field);
    else if (ga.is_ptr && !ga.is_array) {
      alias_forget_like(F, S, PK_INDEX, -1); // (g[i]: an element, or *(g + i))
      alias_forget_like(F, S, PK_DEREF, -1);
    } else if (ga.rec >= 0 || ga.is_array)
      alias_forget_like(F, S, PK_ROOT, -1);
    // an owner (or a struct holding owners) in storage with no place: what
    // it held can't be known, so neither can whether this leaks it (fail
    // closed; globals aren't flow-tracked)
    uint8_t why = untracked_why(F, n->a, false);
    if (F->reporting && why != UT_GLOBAL && !ga.is_array && (ann_own(&ga) || struct_owns(F, &ga)))
      err(F, n->loc, LENDLE_D_UntrackedStore, 1, untracked_text(why ? why : UT_OTHER), NULL);
    if (!ga.is_ptr && !ga.is_array && struct_owns(F, &ga))
      move_struct(F, S, &v, -1, ga.rec, n->loc);
    // an owned global (static T *own g): the owner moves into it (f14)
    if (ann_own(&ga) && !ga.is_array) {
      struct dest d = {DEST_GLOBAL, -1};
      flow_own(F, S, &v, d, n->loc);
      if (F->reporting && reaches_region(F, &ga))
        check_region(F, region_loans(F, v.inner), n->loc, true);
    }
    if (ann_borrow(&ga)) {
      // (the borrow flows into it: &local or an array's address makes a loan)
      const struct iset *ls = flow_borrow(F, S, &v, ga.kind == LENDLE_PK_MUT, e, n->loc, NULL);
      check_lt_dest(F, ga.lt, iset_union(F->A, ls, v.inner), n->loc, true, &v, &ga);
    }
    return v;
  }
  struct ann a = lval_ann(F, n->a, p);
  if (through_ref(F, p, p_depth(F, p)))
    err(F, n->loc, LENDLE_D_AssignThroughRef, 1, place_name(F, p), NULL);
  else if (F->reporting) {
    // **pq = c, with pq = &q and q a shared borrow
    int32_t t = alias_one(aliases(F, S, p));
    if (t >= 0 && through_ref(F, t, p_depth(F, t)))
      err(F, n->loc, LENDLE_D_AssignThroughRef, 1, place_name(F, t), NULL);
  }
  own_use(F, S, p, n->loc, false, false);
  access(F, S, p, A_ASSIGN, n->loc, -1);
  if (slot_prefix(F, p) >= 0)
    slot_mut_use(F, S, vm_get(&S->inner, p_root(F, p)), A_WRITE, n->loc);
  // t[0] = strchr(s, c) with s shared: a mutable slot given a shared borrow
  if (F->reporting && a.is_ptr && a.kind == LENDLE_PK_NONE && !a.fn_ptr && !a.pointee_const &&
      p_depth(F, p) > 0 && !v.has_place && v.callee >= 0 && shared_source(F, n->b))
    err(F, n->loc, v.callee >= 0 ? LENDLE_D_MutFromRefResult : LENDLE_D_MutFromRef, 1,
        callee_name(F, v.callee, "value"), NULL);
  store(F, S, p, &a, &v, e, n->loc);
  if (v.rloan >= 0 && ann_own(&a) && !a.is_array)
    res_bind(F, S, v.rloan, p);
  // (p = malloc(n)) == NULL: the value is held by p now, and the value of
  // the assignment is p's: `a = b = strdup(s)` moves b into a, and
  // `take(a = strdup(s))` moves a (h71)
  // (a borrow or raw pointer is the same value in both: `a = b = x`
  // copies x into each, as before)
  v.own_temp = false;
  v.own_struct = false;
  if (ann_own(&a) && !a.is_array) {
    v.fresh = v.zeroed = false;
    v.has_place = true;
    v.place = p;
    v.ann = a;
    v.arm_a = v.arm_b = -1;
    v.untracked = UT_NONE;
    v.k = V_OWN;
    v.has_addr = false;
    v.derived = false;
    v.bits = lookup_own(F, S, p).bits;
  }
  return v;
}

lifetimes(r) static void init_list(struct LT(fa, r) *F, struct LT(state, r) *S,
                                   int32_t p, int32_t il, int32_t site, lendle_loc loc) {
  struct lendle_nodes nodes = F->nodes;
  struct lendle_list inits = ir_node(nodes, il)->list;
  struct ann a = place_ann(F, p);
  int32_t root = p_root(F, p);
  if (a.is_array) {
    // an array of pointers: what its elements point to (the one element
    // place stands for all of them; the ones not given are NULL)
    int32_t ep = p_index(F, p);
    bool track = tracks_alias_at(F, ep);
    lendle_id at = places_ref(&F->places, p)->type;
    const struct iset *ets = NULL;
    if (track && (at < 0 || inits.n < ir_type(F->tu->types, at)->count))
      ets = iset_one(F->A, ALIAS_NULL);
    for (uint32_t i = 0; i < inits.n; i++) {
      if (!a.is_ptr && a.rec >= 0 && ir_node(nodes, ir_id(inits, i))->kind == LENDLE_N_INITLIST) {
        // an array of structs: each element initializes the one element place
        init_list(F, S, p_index(F, p), ir_id(inits, i), site, loc);
        continue;
      }
      struct LT(absval, r) x = val(F, ir_id(inits, i));
      if (track) {
        const struct iset *ts =
            ir_node(nodes, ir_id(inits, i))->kind == LENDLE_N_IMPLICIT ? NULL : targets(F, S, &x);
        ets = iset_union(F->A, ets, iset_size(ts) ? ts : iset_one(F->A, ALIAS_NULL));
      }
      if (ann_borrow(&a)) {
        const struct iset *ls = flow_borrow(F, S, &x, a.kind == LENDLE_PK_MUT, site, loc, NULL);
        check_lt_dest(F, a.lt, iset_union(F->A, ls, x.inner), loc, false, &x, &a);
        lunion(F, &S->inner, root, ls);
      }
      if (!ann_raw(&a))
        lunion(F, &S->inner, root, x.inner);
    }
    if (track) {
      int32_t c = canon(F, S, ep);
      if (p_depth(F, c) > 0 && precise_key(F, S, c)) {
        via_changed(F, S, c);
        vm_set(F->A, &S->alias, c, alias_cap(F, ets, -1));
      }
    }
    return;
  }
  if (a.rec < 0)
    return;
  const struct lendle_record *rec = ir_record(F->tu->records, a.rec);
  if (!rec->has_def || rec->is_union)
    return;
  uint32_t i = 0;
  for (uint32_t k = 0; k < rec->fields.n; k++) {
    int32_t f = ir_id(rec->fields, k);
    if (i >= inits.n)
      break;
    int32_t init = ir_id(inits, i++);
    struct ann fa = type_ann(F, ir_field(F->tu->fields, f)->type);
    int32_t fp = p_field(F, p, f);
    if (ir_node(nodes, init)->kind == LENDLE_N_INITLIST) {
      init_list(F, S, fp, init, site, loc);
      continue;
    }
    struct LT(absval, r) x = val(F, init);
    if (ir_node(nodes, init)->kind == LENDLE_N_IMPLICIT)
      x.k = V_NULL;
    if (ann_raw(&fa) && !fa.is_array) {
      // a raw pointer: no loan, no move
      if (x.own_temp)
        err(F, loc, LENDLE_D_OwnTempDiscarded, 1, callee_name(F, x.callee, ""), NULL);
    } else if (ann_own(&fa)) {
      struct dest d = {DEST_PLACE, fp};
      set_own(F, S, fp, flow_own(F, S, &x, d, loc), 0);
    } else if (ann_borrow(&fa)) {
      const struct iset *ls = flow_borrow(F, S, &x, fa.kind == LENDLE_PK_MUT, site, loc, NULL);
      check_lt_dest(F, fa.lt, iset_union(F->A, ls, x.inner), loc, false, &x, &fa);
      lunion(F, &S->inner, root, ls);
      lunion(F, &S->inner, root, x.inner);
      alias_store(F, S, fp, targets(F, S, &x), false);
    } else {
      if (fa.is_ptr && !fa.is_array && !fa.fn_ptr)
        alias_store(F, S, fp, targets(F, S, &x), false);
      if (struct_owns(F, &fa))
        move_struct(F, S, &x, fp, fa.rec, loc);
      // an unannotated pointer field (a system struct's) borrows what it
      // is given, as when assigned (store)
      if (fa.is_ptr && fa.kind == LENDLE_PK_NONE && !fa.fn_ptr && !fa.is_array && !x.own_temp)
        lunion(F, &S->inner, root, flow_borrow(F, S, &x, false, site, loc, NULL));
      lunion(F, &S->inner, root, x.inner);
    }
  }
}

// A compound literal creates its (hidden) variable, like a declaration
// with an initializer.
lifetimes(r) static void complit(struct LT(fa, r) *F, struct LT(state, r) *S, int32_t e) {
  struct lendle_nodes nodes = F->nodes;
  const struct lendle_node *n = ir_node(nodes, e);
  int32_t var = n->var;
  vm_erase(&S->outer, var);
  vm_erase(&S->inner, var);
  vm_erase(&S->marks, var);
  vm_erase(&S->alias, var);
  via_changed(F, S, var);
  vm_erase(&S->same, var);
  vm_erase(&S->status, var);
  vm_erase(&S->okv, var);
  mem_forget(S, var);
  erase_sub(F, S, var);
  struct ann a = var_ann(F, var);
  if (n->a >= 0 && ir_node(nodes, n->a)->kind == LENDLE_N_INITLIST) {
    init_list(F, S, var, n->a, e, n->loc);
  } else if (n->a >= 0) {
    struct LT(absval, r) v = val(F, n->a);
    store(F, S, var, &a, &v, e, n->loc);
  }
}

lifetimes(r) static void decl_stmt(struct LT(fa, r) *F, struct LT(state, r) *S,
                                   int32_t e) {
  struct lendle_nodes nodes = F->nodes;
  const struct lendle_node *n = ir_node(nodes, e);
  for (uint32_t i = 0; i + 1 < n->list.n; i += 2) {
    int32_t var = ir_id(n->list, i), init = ir_id(n->list, i + 1);
    struct ann a = var_ann(F, var);
    vm_erase(&S->outer, var);
    vm_erase(&S->inner, var);
    vm_erase(&S->marks, var);
    vm_erase(&S->alias, var);
    via_changed(F, S, var);
    vm_erase(&S->same, var);
    vm_erase(&S->status, var);
    vm_erase(&S->okv, var);
    mem_forget(S, var);
    erase_sub(F, S, var);
    if (ann_own(&a) && !a.is_array) {
      set_own(F, S, var, UNINIT, 0);
      if (init >= 0) {
        struct LT(absval, r) v = val(F, init);
        store(F, S, var, &a, &v, e, n->loc);
        if (v.rloan >= 0)
          res_bind(F, S, v.rloan, var);
      }
      continue;
    }
    if (init < 0) {
      // struct box b; -- its owned fields hold nothing yet
      if (struct_owns(F, &a))
        set_fields(F, S, var, a.rec, UNINIT, 0, 0, false);
      continue;
    }
    if (ir_node(nodes, init)->kind == LENDLE_N_INITLIST) {
      init_list(F, S, var, init, e, n->loc);
      continue;
    }
    struct LT(absval, r) v = val(F, init);
    store(F, S, var, &a, &v, e, n->loc);
  }
}

// byLt: lifetime name -> loans flowing in under it, for one call.
struct lifetimes(r) ltent {
  lendle_id lt;
  const struct iset *ref(r) set;
};
VEC(ltmap, struct LT(ltent, r))

lifetimes(r) static uint32_t lt_slot(const struct arena *ref(r) A, struct LT(ltmap, r) *m,
                                     lendle_id lt) {
  for (uint32_t i = 0; i < m->n; i++)
    if (ltmap_ref(m, i)->lt == lt)
      return i;
  struct LT(ltent, r) e = {lt, NULL};
  ltmap_push(A, m, e);
  return m->n - 1;
}

lifetimes(r) static void lt_union(const struct arena *ref(r) A, struct LT(ltmap, r) *m,
                                  lendle_id lt, const struct iset *ref(r) s) {
  uint32_t i = lt_slot(A, m, lt);
  ltmap_at(m, i)->set = iset_union(A, ltmap_ref(m, i)->set, s);
}

lifetimes(r) static const struct iset *ref(r) lt_get(const struct arena *ref(r) A,
                                                     struct LT(ltmap, r) *m, lendle_id lt) {
  uint32_t i = lt_slot(A, m, lt);
  return ltmap_ref(m, i)->set;
}

// What a result with lifetime X carries: the loans lent under X, and under
// each lifetime argument of the struct a parameter with lifetime X points
// to, which outlives X (arg_outlives_any: the callee may return them).
lifetimes(r) static const struct iset *ref(r) lt_get_implied(const struct arena *ref(r) A,
                                                             const struct LT(sig, r) *s,
                                                             struct LT(ltmap, r) *m, lendle_id x) {
  const struct iset *ls = lt_get(A, m, x);
  if (x == LT_NONE || x == LT_FAILED)
    return ls;
  for (uint32_t i = 0; i < s->np; i++) {
    if (!ann_borrow(anns_ref(&s->params, i)) || i32s_get(&s->plt, i) != x)
      continue;
    for (uint32_t j = 0; j < idlists_ref(&s->pargs, i)->n; j++)
      if (idlist_get(idlists_ref(&s->pargs, i), j) != x)
        ls = iset_union(A, ls, lt_get(A, m, idlist_get(idlists_ref(&s->pargs, i), j)));
  }
  return ls;
}

// An owned 'void *' type: raw memory. Nothing in it is typed, so it can't
// hold owned fields the caller knows about.
lifetimes(r) static bool void_own(const struct LT(fa, r) *F, lendle_id type) {
  if (type < 0)
    return false;
  const struct lendle_type *t = ir_type(F->tu->types, type);
  return t->is_ptr && t->kind == LENDLE_PK_OWN && t->pointee >= 0 &&
         ir_type(F->tu->types, t->pointee)->is_void;
}

// A mutable borrow of struct storage Q given to a callee (not drop, clear
// or memset): it may rewrite the owned fields, which stay owned (an init
// function, `init`, fills them in).
lifetimes(r) static void lend_mut(struct LT(fa, r) *F, struct LT(state, r) *S, int32_t q,
                                  lendle_loc aloc, bool init) {
  // an init function fills in fields that were moved out or dropped too;
  // any other callee is taken to leave those alone
  if (init)
    erase_sub(F, S, q);
  else
    erase_live(F, S, q);
  alias_forget_at(F, S, q);
  ivec_erase_sorted(&S->zeroed, p_root(F, q));
  if (p_depth(F, q) == 1)
    mem_forget(S, p_root(F, q));
  // a local struct's owned fields are still owned afterwards, and so are
  // those of a struct inside fresh memory (an init function)
  if (!p_has_deref(F, q) || ivec_has_sorted(&S->fresh, p_root(F, q)))
    own_fields_init(F, S, q, aloc, !init);
  const struct iset *as = aliases(F, S, q);
  for (uint32_t k = 0; k < iset_size(as); k++) {
    if (iset_get(as, k) == ALIAS_UNKNOWN)
      continue;
    if (init)
      erase_sub(F, S, iset_get(as, k));
    else
      erase_live(F, S, iset_get(as, k));
    if (!p_has_deref(F, iset_get(as, k)))
      own_fields_init(F, S, iset_get(as, k), aloc, !init);
  }
}

// The owned fields of struct storage Q (record REC) are freed and null.
lifetimes(r) static void clear_fields(struct LT(fa, r) *F, struct LT(state, r) *S, int32_t q,
                                      lendle_id rec, lendle_loc aloc) {
  erase_sub(F, S, q);
  if (p_depth(F, q) == 1)
    mem_forget(S, p_root(F, q));
  set_fields(F, S, q, rec, NUL, aloc, 0, false);
  const struct iset *as = aliases(F, S, q);
  for (uint32_t k = 0; k < iset_size(as); k++) {
    if (iset_get(as, k) == ALIAS_UNKNOWN)
      continue;
    erase_sub(F, S, iset_get(as, k));
    set_fields(F, S, iset_get(as, k), rec, NUL, aloc, 0, false);
  }
}

// Add `bits` to every owned field of struct storage P (nested members
// included).
lifetimes(r) static void fields_or(struct LT(fa, r) *F, struct LT(state, r) *S, int32_t p,
                                   lendle_id rec, uint8_t bits, uint32_t depth) {
  const struct lendle_record *R = ir_record(F->tu->records, rec);
  if (!R->has_def || R->is_union || depth > FIELD_DEPTH)
    return;
  for (uint32_t i = 0; i < R->fields.n; i++) {
    struct ann fa;
    int32_t fp = field_place(F, p, ir_id(R->fields, i), &fa);
    if (fp < 0)
      continue;
    if (ann_own(&fa) && !fa.is_array) {
      struct owninfo o = lookup_own(F, S, fp);
      set_own(F, S, fp, o.bits | bits, o.where);
    } else if (struct_owns(F, &fa))
      fields_or(F, S, fp, fa.rec, bits, depth + 1);
  }
}

// memset(&s, 0, n), q = s: what it points to is zero now. Owned fields
// (or an owned pointer) must not hold anything; they are NULL afterwards.
lifetimes(r) static void memset_zero(struct LT(fa, r) *F, struct LT(state, r) *S, int32_t q,
                                     lendle_loc aloc) {
  struct ann qa = place_ann(F, q);
  if (F->reporting && struct_owns(F, &qa)) {
    int32_t held = field_with(F, S, q, qa.rec, INIT, 0);
    if (held >= 0)
      err(F, aloc, LENDLE_D_Overwrite, 1, place_name(F, held), NULL);
  }
  if (p_depth(F, q) == 1 && places_ref(&F->places, q)->pk == PK_DEREF)
    ivec_insert_sorted(F->A, &S->zeroed, p_root(F, q));
  alias_forget_at(F, S, q); // (pointers in it are NULL now)
  if (ann_own(&qa) && !qa.is_array) {
    if (F->reporting && (lookup_own(F, S, q).bits & INIT) && !loose_at(F, S, q))
      err(F, aloc, LENDLE_D_Overwrite, 1, place_name(F, q), NULL);
    erase_sub(F, S, q);
    set_own(F, S, q, NUL, 0);
  } else if (struct_owns(F, &qa)) {
    erase_live(F, S, q);
    set_fields(F, S, q, qa.rec, NUL, 0, 0, false);
  }
}

// The contents (struct effect) argument v reaches for a parameter with
// effect ef: the owned (or out-only borrowed) pointer it points to when
// ef->out and there is one, else the storage it points to (fields), or -1.
// *out says which.
lifetimes(r) static int32_t contents_of(struct LT(fa, r) *F, const struct LT(absval, r) *v,
                                        const struct effect *ef, bool *out) {
  *out = false;
  int32_t q = -1;
  if (v->has_addr) {
    q = v->addr;
    // an array passed by decay (sb_t b; sb_free(b), h65): its elements
    if (place_ann(F, q).is_array)
      q = p_index(F, q);
  } else if (v->has_place && ef->out && !v->derived && ann_borrow(&v->ann) &&
             v->ann.inner_kind == LENDLE_PK_OWN)
    q = p_deref(F, v->place); // an out-parameter passed on (*data)
  else if (v->has_place && (ann_own(&v->ann) || v->ann.kind == LENDLE_PK_MUT ||
                            v->ann.kind == LENDLE_PK_NONE ||
                            (v->ann.kind == LENDLE_PK_REF && ef->post[0] == POST_NONE)))
    q = p_deref(F, v->place);
  if (q >= 0 && ef->out) {
    struct ann qa = place_ann(F, q);
    *out = ann_own(&qa) && !qa.is_array;
  }
  return q;
}

// The contract's precondition on contents q.
lifetimes(r) static void contents_pre(struct LT(fa, r) *F, const struct LT(state, r) *S, int32_t q,
                                      bool out, const struct effect *ef, lendle_loc aloc) {
  if (out) {
    // T *own *uninit: out only. The callee sets *p without reading or
    // freeing it, so p may hold nothing, but must not still own something
    // (it would leak). T *own *p: the callee may free or replace *p, so
    // it must be valid.
    if (ef->pre == PRE_EMPTY) {
      if (F->reporting && (lookup_own(F, S, q).bits & INIT) && !loose_at(F, S, q))
        err(F, aloc, LENDLE_D_InitLeaks, 2, place_name(F, q), place_name(F, q));
    } else
      own_use(F, S, q, aloc, true, false);
    return;
  }
  struct ann qa = place_ann(F, q);
  if (!F->reporting || !struct_owns(F, &qa))
    return;
  if (ef->pre == PRE_EMPTY) {
    // T *uninit: the callee sets the owned fields without freeing what they
    // held, so they must not hold anything
    int32_t held = field_with(F, S, q, qa.rec, INIT, 0);
    if (held >= 0)
      err(F, aloc, LENDLE_D_InitLeaks, 2, place_name(F, q), place_name(F, held));
  } else if (ef->pre == PRE_VALID) {
    // anything else reads or releases them: they must hold values (or
    // NULL), as Rust's &T and &mut T need an initialized T
    int32_t un = field_with(F, S, q, qa.rec, UNINIT, 0);
    if (un >= 0)
      err(F, aloc, LENDLE_D_UseUninit, 1, place_name(F, un), NULL);
  }
}

// Contents q as they are afterwards (post: enum post).
lifetimes(r) static void contents_post(struct LT(fa, r) *F, struct LT(state, r) *S, int32_t q,
                                       bool out, const struct effect *ef, uint8_t post,
                                       lendle_loc aloc) {
  if (post == POST_NONE)
    return;
  if (out) {
    if (post == POST_UNTOUCHED) {
      // left alone, or set to NULL
      if (ef->pre == PRE_EMPTY) {
        struct owninfo o = lookup_own(F, S, q);
        set_own(F, S, q, o.bits | NUL, o.where);
      }
      return;
    }
    uint8_t nb = post == POST_NULLED ? NUL : post == POST_RELEASED ? MOVED : INIT;
    erase_sub(F, S, q);
    set_own(F, S, q, nb, aloc);
    set_own_aliases(F, S, q, nb, aloc);
    return;
  }
  struct ann qa = place_ann(F, q);
  if (!struct_owns(F, &qa)) {
    // a buffer: the callee may have rewritten it
    if (post != POST_UNTOUCHED)
      lend_mut(F, S, q, aloc, post == POST_FILLED);
    return;
  }
  switch (post) {
  case POST_KEEP:
    lend_mut(F, S, q, aloc, false);
    break;
  case POST_FILLED:
    lend_mut(F, S, q, aloc, true);
    break;
  case POST_RELEASED: {
    // the callee released them (a destructor of a struct the caller owns,
    // like Rust's drop_in_place): moved out, an error to use until set
    // again (an init function, or an assignment)
    erase_live(F, S, q);
    if (p_depth(F, q) == 1)
      mem_forget(S, p_root(F, q));
    set_fields(F, S, q, qa.rec, MOVED, aloc, 0, true);
    const struct iset *as = aliases(F, S, q);
    for (uint32_t k = 0; k < iset_size(as); k++) {
      if (iset_get(as, k) == ALIAS_UNKNOWN)
        continue;
      erase_live(F, S, iset_get(as, k));
      set_fields(F, S, iset_get(as, k), qa.rec, MOVED, aloc, 0, true);
    }
    break;
  }
  case POST_NULLED:
    // freed and left null (Vec::clear, curl's Curl_dyn_free): the struct
    // stays usable, empty
    clear_fields(F, S, q, qa.rec, aloc);
    break;
  case POST_UNTOUCHED:
    // on the outcome the effect skips: an init function's storage is left
    // alone or set to null; a drop or clear parameter was lent as a plain
    // mutable borrow
    if (ef->pre == PRE_EMPTY)
      fields_or(F, S, q, qa.rec, NUL, 0);
    else if (ef->post[0] == POST_RELEASED || ef->post[1] == POST_RELEASED ||
             ef->post[0] == POST_NULLED || ef->post[1] == POST_NULLED)
      lend_mut(F, S, q, aloc, false);
    break;
  default:
    break;
  }
}

// The effect ef (outcome post) of a call on what argument v reaches; with
// `pre`, its precondition is checked first. Both arms of `c ? &a : &b`
// may be the one: each gets the effect in a copy of the state, and the two
// are joined (a weak update, as for any place a call may or may not write).
lifetimes(r) static void arg_effect(struct LT(fa, r) *F, struct LT(state, r) *S,
                                    const struct LT(absval, r) *v, const struct effect *ef,
                                    uint8_t post, lendle_loc aloc, bool pre) {
  if (ef->self[0] != POST_NONE)
    return; // an owned parameter: the value itself moves (flow_own)
  if (v->arm_a >= 0) {
    struct LT(absval, r) x = arm_val(F, v, v->arm_a);
    struct LT(absval, r) y = arm_val(F, v, v->arm_b);
    struct LT(state, r) other;
    memset(&other, 0, sizeof other);
    state_copy(F->A, &other, S);
    arg_effect(F, S, &x, ef, post, aloc, pre);
    arg_effect(F, &other, &y, ef, post, aloc, pre);
    join_into(F, S, &other);
    return;
  }
  bool out = false;
  int32_t q = contents_of(F, v, ef, &out);
  if (q < 0) {
    // what it reaches has no place: an effect that changes or needs
    // something of it can't be recorded (fail closed). A plain mutable or
    // shared borrow leaves it valid, so that is fine.
    bool matters = ef->pre == PRE_EMPTY;
    for (int k = 0; k < 2; k++)
      if (ef->post[k] == POST_RELEASED || ef->post[k] == POST_NULLED)
        matters = true;
    if (matters && pre && F->reporting && v->k != V_NULL && v->untracked != UT_GLOBAL &&
        !(v->has_place && ann_borrow(&v->ann) && v->ann.kind == LENDLE_PK_REF)) {
      const char *eff = ef->pre == PRE_EMPTY ? "uninit"
                        : ef->post[0] == POST_RELEASED || ef->post[1] == POST_RELEASED ? "drop"
                        : ef->post[0] == POST_NULLED || ef->post[1] == POST_NULLED ? "clear"
                                                                                   : "uninit";
      err(F, aloc, LENDLE_D_UntrackedEffect, 2,
          untracked_text(v->untracked ? v->untracked : UT_OTHER), eff);
    }
    return;
  }
  if (pre)
    contents_pre(F, S, q, out, ef, aloc);
  contents_post(F, S, q, out, ef, post, aloc);
}

// A status-correlated effect of call site SITE on parameter PA (argument
// v) has been applied to S; F->cs_none is the state before it. Make
// cs_none the state where it doesn't happen, and S the join of the two,
// with the ownership entries that differ tagged with the site and what
// they hold on success and on failure (refine_status picks one at a test
// of the status). On failure an out-parameter or init function's
// storage is left alone or set to null; a drop or clear parameter is lent
// as a plain mutable borrow; an owned parameter stays the caller's.
lifetimes(r) static void cond_effect(struct LT(fa, r) *F, struct LT(state, r) *S,
                                     struct LT(state, r) *none, const struct LT(absval, r) *v,
                                     const struct ann *pa, const struct effect *ef, uint8_t site,
                                     lendle_loc aloc) {
  arg_effect(F, none, v, ef, POST_UNTOUCHED, aloc, false);
  struct LT(state, r) eff;
  memset(&eff, 0, sizeof eff);
  state_copy(F->A, &eff, S);
  join_into(F, S, none);
  if (!site)
    return;
  bool when_ok = pa->when == LENDLE_WHEN_OK;
  for (uint32_t i = 0; i < S->owned.n; i++) {
    int32_t p = ord_place(F, ownvec_ref(&S->owned, i)->ord);
    struct owninfo a = lookup_own(F, &eff, p), b = lookup_own(F, none, p);
    if (a.bits == b.bits)
      continue;
    ownvec_at(&S->owned, i)->ver = site;
    ownvec_at(&S->owned, i)->okb = when_ok ? a.bits : b.bits;
    ownvec_at(&S->owned, i)->errb = when_ok ? b.bits : a.bits;
    if (!ownvec_ref(&S->owned, i)->where)
      ownvec_at(&S->owned, i)->where = a.where ? a.where : aloc;
  }
}

static const struct sig no_sig = {.name = CALLEE_FNPTR,
                                  .ret = {.lt = LT_NONE, .rec = -1},
                                  .rlt = LT_NONE,
                                  .rilt = LT_NONE,
                                  .builtin = B_NONE,
                                  .ret_fail = RET_OK,
                                  .take = -1,
                                  .out_i = -1,
                                  .out_src = -1,
                                  .null_own = -1,
                                  .ret_mem = RM_NONE};

// The callee's implicit 'region outlives lifetime x: a borrowed parameter
// with lifetime x reaches a 'region field (p: &'a T<'r> gives 'r: 'a), so
// region memory may come back under x.
lifetimes(r) static bool sig_region_outlives(struct LT(fa, r) *F, const struct LT(sig, r) *s,
                                             lendle_id x) {
  if (x == F->T->s_static || x == F->T->s_region || x == LT_NONE || x == LT_FAILED)
    return false;
  for (uint32_t i = 0; i < s->np; i++)
    if (i32s_get(&s->plt, i) == x && ann_borrow(anns_ref(&s->params, i)) &&
        reaches_region(F, anns_ref(&s->params, i)))
      return true;
  return false;
}

// The callee's implicit 'region at this call: the innermost region open
// here, else this function's own.
lifetimes(r) static int32_t current_region_loan(struct LT(fa, r) *F, const struct LT(state, r) *S,
                                                int32_t e) {
  if (S->regions.n)
    return mk_region_loan(F, e, ivec_get(&S->regions, S->regions.n - 1));
  return mk_base_region_loan(F, e);
}

// A callee was given argument v for an out-parameter T *ref(a) *out (or a
// libc T **): the pointer v points to now holds a borrow with loans ls,
// or, unless `strong` (the callee always writes it: strtol), still its old
// value. Like `*v = x` with x carrying ls, so a place the caller can see
// is checked as such a store would be. A write that happens only when
// status-correlated call site `site` succeeds (fails, !when_ok) leaves old
// or new loans, tagged so that a test of the status picks one (apply_site).
lifetimes(r) static void out_store(struct LT(fa, r) *F, struct LT(state, r) *S,
                                   const struct LT(absval, r) *v, const struct iset *ref(r) ls,
                                   bool strong, uint8_t site, bool when_ok, lendle_loc loc) {
  int32_t q = -1;
  if (v->has_addr)
    q = v->addr;
  else if (v->has_place && v->ann.is_ptr && !v->derived)
    q = p_deref(F, v->place);
  if (q < 0) {
    // through a borrow from somewhere else (slot(&r)): in the locals it
    // mutably borrows, as store() does
    for (uint32_t i = 0; i < iset_size(v->outer) && iset_size(ls); i++) {
      struct loan L = loans_get(&F->loans, iset_get(v->outer, i));
      if (L.mut && L.place >= 0 && L.param < 0 && L.region < 0)
        lunion(F, &S->inner, p_root(F, L.place), ls);
    }
    return;
  }
  struct ann qa = place_ann(F, q);
  if (strong)
    out_set(F, S, q);
  if (F->reporting) {
    struct LT(absval, r) x = av_unknown();
    x.k = V_BORROW;
    check_store_escape(F, q, &qa, ls, &x, loc);
    int32_t t = canon(F, S, q);
    if (t >= 0 && t != q) {
      struct ann ta = place_ann(F, t);
      check_store_escape(F, t, &ta, ls, &x, loc);
    }
    if (ann_borrow(&qa))
      check_lt_dest(F, qa.lt, ls, loc, visible_place(F, S, q), NULL, &qa);
  }
  int32_t root = p_root(F, q);
  // (a field or an element: what it points to now isn't known)
  if (p_depth(F, q) > 0)
    alias_forget_at(F, S, q);
  if (p_depth(F, q) == 0) {
    vm_erase(&S->stl, root);
    if (site && !strong) {
      const struct iset *old = vm_get(&S->outer, root);
      const struct iset *t = iset_one(F->A, -(int32_t)site);
      for (uint32_t k = 0; k < iset_size(old); k++)
        if (!iset_has(ls, iset_get(old, k)))
          t = iset_add(F->A, t, iset_get(old, k) * 2 + (when_ok ? 0 : 1));
      for (uint32_t k = 0; k < iset_size(ls); k++)
        if (!iset_has(old, iset_get(ls, k)))
          t = iset_add(F->A, t, iset_get(ls, k) * 2 + (when_ok ? 1 : 0));
      lunion(F, &S->outer, root, ls);
      if (iset_size(t) > 1)
        vm_set(F->A, &S->stl, root, t);
    } else if (strong) {
      if (u8s_get(&F->deref_loans, root)) {
        kill_loans_through(F, S, root);
        ls = kill_through(F, ls, root);
      }
      lset(F, &S->outer, root, ls);
    } else
      lunion(F, &S->outer, root, ls);
    if (is_borrow_var(F, root)) {
      // it may point somewhere else now
      if (strong) {
        check_moved_through(F, S, root, loc);
        erase_sub(F, S, root);
      }
      if (tracks_alias(F, root)) {
        const struct iset *as = vm_get(&S->alias, root);
        if (strong || iset_size(as)) {
          via_changed(F, S, root);
          vm_set(F->A, &S->alias, root,
                 strong ? iset_one(F->A, ALIAS_UNKNOWN) : iset_add(F->A, as, ALIAS_UNKNOWN));
        }
      }
      vm_erase(&S->same, root);
    }
    return;
  }
  // (always written, into *P with P a T **: what P points to is that one
  // pointer, so its old loans are gone, except the caller's placeholder)
  if (strong && q == p_deref(F, root) && place_ann(F, q).is_ptr) {
    const struct iset *old = vm_get(&S->inner, root), *keep = ls;
    for (uint32_t k = 0; k < iset_size(old); k++)
      if (loans_ref(&F->loans, iset_get(old, k))->param == root)
        keep = iset_add(F->A, keep, iset_get(old, k));
    lset(F, &S->inner, root, keep);
  } else
    lunion(F, &S->inner, root, ls);
  // through a local alias (pp = &s; get(pp, b)): in what it points to
  const struct iset *as = aliases(F, S, q);
  for (uint32_t i = 0; i < iset_size(as); i++) {
    int32_t t = iset_get(as, i);
    if (t == ALIAS_UNKNOWN)
      continue;
    lunion(F, p_depth(F, t) == 0 ? &S->outer : &S->inner, p_root(F, t), ls);
    if (p_depth(F, t) == 0)
      vm_erase(&S->stl, p_root(F, t));
  }
}

// Parameter j of S is tied by a shared borrow (ref(bk)) to parameter i:
// itself, what it points to, or a struct's borrowed fields.
lifetimes(r) static bool shared_tie(const struct LT(fa, r) *F, const struct LT(sig, r) *s,
                                    uint32_t j, uint32_t i) {
  if (j >= s->np || i >= s->np)
    return false;
  (void)F;
  if (i32s_get(&s->tie, j) == (int32_t)i && anns_ref(&s->params, j)->kind == LENDLE_PK_REF)
    return true;
  if (i32s_get(&s->itie, j) == (int32_t)i || i32s_get(&s->atie, j) == (int32_t)i)
    return true; // (a mut(bk) pointee or field is still a borrow of bk, checked as one below)
  return false;
}

// Argument j is tied by a shared borrow to an owned parameter.
lifetimes(r) static bool tied_to_own(const struct LT(fa, r) *F, const struct LT(sig, r) *s,
                                     uint32_t j) {
  if (j >= s->np)
    return false;
  for (uint32_t i = 0; i < s->np; i++)
    if (i != j && ann_own(anns_ref(&s->params, i)) && shared_tie(F, s, j, i))
      return true;
  return false;
}

// HELD without the loans the arguments tied to argument i by a shared
// borrow carry into what place X (argument i's) points to.
lifetimes(r) static const struct iset *ref(r) minus_tied(struct LT(fa, r) *F,
                                                         const struct LT(sig, r) *s,
                                                         const struct LT(absvals, r) *av,
                                                         const struct LT(isets, r) *argLoans,
                                                         uint32_t na, int32_t i, int32_t x,
                                                         const struct iset *ref(r) held) {
  if (!iset_size(held))
    return held;
  const struct iset *t = NULL;
  for (uint32_t j = 0; j < na; j++) {
    if (j == (uint32_t)i || !shared_tie(F, s, j, (uint32_t)i))
      continue;
    t = iset_union(F->A, t, iset_union(F->A, isets_get(argLoans, j), absvals_ref(av, j)->outer));
    if (i32s_get(&s->itie, j) == i || i32s_get(&s->atie, j) == i)
      t = iset_union(F->A, t, absvals_ref(av, j)->inner);
  }
  if (!iset_size(t))
    return held;
  const struct iset *out = NULL;
  for (uint32_t k = 0; k < iset_size(held); k++) {
    int32_t l = iset_get(held, k);
    struct loan L = loans_get(&F->loans, l);
    bool below = L.place >= 0 && L.place != x && !L.mut && is_prefix(F, x, L.place);
    if (!(below && iset_has(t, l)))
      out = iset_add(F->A, out, l);
  }
  return out;
}

lifetimes(r) static struct LT(absval, r) call(struct LT(fa, r) *F,
                                              struct LT(state, r) *S, int32_t e) {
  struct lendle_nodes nodes = F->nodes;
  const struct lendle_node *n = ir_node(nodes, e);
  const struct arena *A = F->A;
  struct LT(absval, r) res = av_unknown();
  bool direct = n->sig >= 0;
  const struct LT(sig, r) *sig = direct ? sigs_ref(F->sigs, n->sig) : &no_sig;
  uint32_t na = n->list.n / 2;
  struct LT(absvals, r) av = absvals_new(A, na + 1);
  struct LT(isets, r) argLoans = isets_znew(A, na + 1);
  struct LT(ivecs, r) created = ivecs_znew(A, na + 1);
  struct LT(bools, r) createdMut = bools_znew(A, na + 1);
  struct LT(ltmap, r) byLt = {NULL, 0, 0};
  const struct iset *allPtrLoans = NULL;
  const struct iset *rgn = NULL; // region loans given to the call
  bool moved = false; // an earlier argument of this call moved something
  struct LT(state, r) none; // the state if a status-correlated effect doesn't happen
  memset(&none, 0, sizeof none);

  // a status-correlated call: its site, which tags the effects that
  // depend on its result
  uint8_t site = 0;
  if (direct && sig->status) {
    site = u8s_get(&F->site_of, e);
    if (!site && F->nsites < 255) {
      site = (uint8_t)++F->nsites;
      *u8s_at(&F->site_of, e) = site;
      *i32s_at(&F->site_node, site) = e;
    }
  }

  // Borrows tied to a parameter (docs/core.md): an argument tied by a
  // shared borrow to an owned parameter (a cursor into the buffer the
  // callee takes) is read first, before that buffer moves into the call
  // (ord); a variable this call overwrites through an uninit or in/out
  // out-parameter doesn't hold its old loans past it (scope_skip).
  for (uint32_t i = 0; i < na; i++) {
    *absvals_at(&av, i) = val(F, ir_id(n->list, 2 * i));
    // (f(&p): the callee may re-point p)
    if (absvals_ref(&av, i)->has_addr)
      via_changed(F, S, absvals_ref(&av, i)->addr);
  }
  if (direct && sig->tie_err == TE_FNPTR && F->reporting)
    err(F, n->loc, LENDLE_D_TieBad, 2, "a function pointer type",
        "it can't tie a borrow to the result (ref(return), ref(p, return)): its parameter names "
        "aren't part of the type; call the function by name");
  struct LT(u32s, r) ord = u32s_new(A, na + 1);
  struct LT(bools, r) done = bools_znew(A, na + 1);
  uint32_t no = 0;
  for (uint32_t i = 0; i < na; i++)
    if (direct && tied_to_own(F, sig, i))
      *u32s_at(&ord, no++) = i;
  for (uint32_t i = 0; i < na; i++)
    if (!(direct && tied_to_own(F, sig, i)))
      *u32s_at(&ord, no++) = i;
  uint32_t skip0 = F->scope_skip.n;
  for (uint32_t i = 0; i < na && direct && i < sig->np; i++) {
    struct ann pa = anns_get(&sig->params, i);
    if (!((pa.is_uninit && pa.when == LENDLE_WHEN_ALWAYS && i32s_get(&sig->ilt, i) != LT_NONE) ||
          bools_get(&sig->inout, i)))
      continue;
    if (absvals_ref(&av, i)->has_addr && p_depth(F, absvals_ref(&av, i)->addr) == 0)
      ivec_push(A, &F->scope_skip, p_root(F, absvals_ref(&av, i)->addr) * 2);
    else if (absvals_ref(&av, i)->has_place && p_depth(F, absvals_ref(&av, i)->place) == 0 &&
             absvals_ref(&av, i)->ann.is_ptr && !absvals_ref(&av, i)->derived)
      ivec_push(A, &F->scope_skip, absvals_ref(&av, i)->place * 2 + 1);
  }

  for (uint32_t oi = 0; oi < na; oi++) {
    uint32_t i = u32s_get(&ord, oi);
    int32_t arg = ir_id(n->list, 2 * i);
    lendle_loc aloc = (lendle_loc)ir_id(n->list, 2 * i + 1);
    struct LT(absval, r) v = absvals_get(&av, i);
    // an effect that happens only on success (failure): the state if it
    // doesn't, joined in afterwards
    // (past 255 call sites the outcome can't be tracked: both are kept,
    // untagged, so the place is only maybe taken, which no test resolves)
    bool cond = i < sig->np && anns_ref(&sig->params, i)->when != LENDLE_WHEN_ALWAYS;
    if (cond)
      state_copy(A, &none, S);
    do {
      // sink2(p, p): the arguments were read before any of them moved, so
      // check again what an earlier one moved
      if (moved && v.has_place)
        own_use(F, S, v.place, aloc, true, false);
      // a struct passed by value moves its owned fields into the callee
      struct ann ta = type_ann(F, ir_node(nodes, arg)->type);
      if (struct_owns(F, &ta)) {
        // (in the `...` of a function not known to only lend: as an owner
        // there, h67, h75)
        if (direct && !(i < sig->np) && sig->variadic && !sig->system &&
            sig->format == LENDLE_FMT_NONE && !sig->va_keep && F->reporting) {
          struct LT(sbuf, r) b = {NULL, 0, 0};
          sb_add(F->A, &b, v.has_place ? "'" : "the result of '");
          sb_add(F->A, &b,
                 v.has_place ? place_name(F, v.place) : callee_name(F, v.callee, "a call"));
          sb_add(F->A, &b, "'");
          err(F, aloc, LENDLE_D_VariadicOwner, 2, b.s, callee_name(F, sig->name, "the callee"));
        }
        move_struct(F, S, &v, -1, ta.rec, aloc);
        moved = true;
      }
      struct ann pa = {0};
      pa.lt = LT_NONE;
      pa.rec = -1;
      bool known = direct && i < sig->np;
      if (known)
        pa = anns_get(&sig->params, i);
      else if (ir_node(nodes, arg)->flags & LENDLE_F_PTR) {
        pa.is_ptr = true;
        // variadic / unknown: assume read only, except scanf's outputs
        pa.pointee_const =
            !(direct && (sig->builtin == B_SCANF || sig->format == LENDLE_FMT_SCANF));
        // ...and a checked variadic function may write through a pointer
        // to non-const data it gets there (va_arg is a plain T *): lent
        // mutably (h75)
        // (not a string literal: char[] in C, but never written)
        int32_t lit = arg;
        while (lit >= 0 && (ir_node(nodes, lit)->kind == LENDLE_N_ICAST ||
                            ir_node(nodes, lit)->kind == LENDLE_N_ECAST))
          lit = ir_node(nodes, lit)->a;
        if (direct && sig->variadic && !sig->system && sig->format == LENDLE_FMT_NONE &&
            !type_ann(F, ir_node(nodes, arg)->type).pointee_const &&
            !(lit >= 0 && ir_node(nodes, lit)->kind == LENDLE_N_STRING))
          pa.pointee_const = false;
        // an owner in the `...` of a function that isn't known to only
        // lend it (libc, a printf- or scanf-style format): it may take it
        // (va_arg into an owner), and nothing says so (fail closed, h67).
        // What it holds afterwards is unknown, so nothing follows on.
        if (direct && sig->variadic && !sig->system && sig->format == LENDLE_FMT_NONE &&
            !sig->va_keep &&
            (ann_own(&v.ann) || v.k == V_OWN || v.own_temp) && v.k != V_NULL && !v.derived) {
          if (F->reporting)
          {
            struct LT(sbuf, r) b = {NULL, 0, 0};
            sb_add(F->A, &b, v.has_place ? "'" : "the result of '");
            sb_add(F->A, &b,
                   v.has_place ? place_name(F, v.place) : callee_name(F, v.callee, "a call"));
            sb_add(F->A, &b, "'");
            err(F, aloc, LENDLE_D_VariadicOwner, 2, b.s, callee_name(F, sig->name, "the callee"));
          }
          if (v.has_place) {
            erase_sub(F, S, v.place);
            set_own(F, S, v.place, UNKNOWN, aloc);
          }
          continue;
        }
      }
      // a callee that may keep what it is given (enum keep; docs/core.md,
      // "Calls lendle can't see"): a pointer it keeps must live for the
      // whole program, or be an owner, which moves in (with what it holds)
      uint8_t kp = known ? u8s_get(&sig->keep, i)
                   : direct && sig->va_keep ? (uint8_t)KEEP_SELF
                                            : (uint8_t)KEEP_NONE;
      if (v.rawp || (ir_node(nodes, arg)->flags & LENDLE_F_NPC) || v.k == V_NULL)
        kp = KEEP_NONE;
      // (in the `...`, by the argument's type, as for a named parameter: a
      // library's handle is its own memory, and const data that holds no
      // pointer, or const void, is only read)
      if (!known && kp != KEEP_NONE && ir_node(nodes, arg)->type >= 0) {
        const struct lendle_type *at = ir_type(F->tu->types, ir_node(nodes, arg)->type);
        lendle_id apt = at->is_ptr && !at->fn_ptr ? at->pointee : -1;
        if (apt >= 0 &&
            (type_opaque(F->tu, apt) ||
             (at->pointee_const && (ir_type(F->tu->types, apt)->is_void ||
                                    !type_holds_ptr(F->tu, apt, 0)))))
          kp = KEEP_NONE;
      }
      if (kp == KEEP_SELF && pa.is_ptr && !ann_raw(&pa) &&
          (ann_own(&v.ann) || v.k == V_OWN || v.own_temp) && !v.derived) {
        check_kept(F, v.inner, aloc, sig->name, !known);
        struct dest d = {DEST_PARAM, sig->name};
        flow_own(F, S, &v, d, aloc);
        moved = true;
        continue;
      }
      // a raw parameter: nothing is lent or moved (the callee keeps no
      // loan and takes nothing; docs/core.md, "Raw pointers")
      if (ann_raw(&pa)) {
        if (v.own_temp && F->reporting)
          err(F, aloc, LENDLE_D_OwnTempDiscarded, 1, callee_name(F, v.callee, ""), NULL);
        continue;
      }
      if (pa.is_ptr && pa.kind == LENDLE_PK_OWN) {
        struct dest d = {DEST_PARAM, sig->name};
        // read_sink(p, p): lent to this call by an earlier argument, so it
        // can't be moved (or freed) by this one
        if (v.has_place && F->reporting)
          for (uint32_t j = 0; j < na; j++)
            for (uint32_t k = 0; k < ivecs_ref(&created, j)->n && bools_get(&done, j); k++) {
              struct loan L = loans_get(&F->loans, ivec_get(ivecs_at(&created, j), k));
              if (L.place < 0 || !is_prefix(F, v.place, L.place))
                continue;
              if (err(F, aloc,
                      sig->builtin == B_FREE ? LENDLE_D_FreeBorrowed : LENDLE_D_MoveBorrowed, 1,
                      place_name(F, v.place), NULL))
                note(F, L.loc, LENDLE_N_BorrowHere, 1, place_name(F, L.place));
              j = na;
              break;
            }
        // what the arguments tied to it by a shared borrow carry (cursors
        // into it) go into the call with it: the callee is held to them
        // borrowing from it. Variables still holding them afterwards are
        // checked as usual (they'd dangle).
        const struct iset *saved_own = F->held_own;
        if (direct && known && v.has_place)
          F->held_own = minus_tied(F, sig, &av, &argLoans, na, (int32_t)i, v.place, F->held_own);
        if (sig->builtin == B_FREE && (int32_t)i == sig->take) {
          free_value(F, S, &v, d, n->loc, aloc);
        } else {
          flow_own(F, S, &v, d, aloc);
        }
        F->held_own = saved_own;
        // a temporary taken on one outcome only: on the other nobody owns
        // it, as nothing names it (list_add(l, strdup(s)), h51)
        if (known && v.own_temp && F->reporting &&
            (effects_ref(&sig->eff, i)->self[OK_SIDE] == POST_UNTOUCHED ||
             effects_ref(&sig->eff, i)->self[ERR_SIDE] == POST_UNTOUCHED))
          err(F, aloc, LENDLE_D_OwnTempTakenOnOne, 2, callee_name(F, v.callee, ""),
              callee_name(F, sig->name, "the callee"));
        moved = true;
        for (uint32_t j = 0; j < idlists_ref(&sig->pargs, i)->n; j++)
          lt_union(A, &byLt, idlist_get(idlists_ref(&sig->pargs, i), j), v.inner);
        if (reaches_region(F, &pa))
          rgn = iset_union(A, rgn, region_loans(F, v.inner));
        continue;
      }
      if (pa.is_ptr) {
        bool mutDest = pa.kind == LENDLE_PK_MUT || (pa.kind == LENDLE_PK_NONE && !pa.pointee_const);
        // storage given to an init function may have had its owned fields
        // moved out or dropped (or, for an out-parameter, hold nothing yet):
        // it is being filled in again
        // (memset(p, 0, n) overwrites fields that were dropped, too)
        F->lend_uninit = (known && pa.is_uninit) ||
                         (i == 0 && sig->builtin == B_MEMSET && na >= 2 &&
                          (ir_node(nodes, ir_id(n->list, 2))->flags & LENDLE_F_NPC));
        *isets_at(&argLoans, i) = flow_borrow(F, S, &v, mutDest, arg, aloc, ivecs_at(&created, i));
        F->lend_uninit = false;
        *bools_at(&createdMut, i) = mutDest;
        if (kp != KEEP_NONE)
          check_kept(F,
                     kp == KEEP_SELF ? iset_union(A, isets_get(&argLoans, i), v.inner) : v.inner,
                     aloc, sig->name, !known);
        // &owner for a checked T ** parameter: the callee may put a borrowed
        // pointer where the caller keeps an owner (Rust: &mut Box<T> isn't
        // &mut &T)
        // (a raw slot: check_raw's slot rule says so, h79)
        if (known && v.has_addr && mutDest && !pa.pointee_const && pa.inner_kind != LENDLE_PK_OWN &&
            pa.inner_kind != LENDLE_PK_RAW && F->reporting &&
            !ir_sig(F->tu->sigs, n->sig)->system && !ir_sig(F->tu->sigs, n->sig)->unsafe_file) {
          struct ann oa = place_ann(F, v.addr);
          lendle_id pt = ir_node(nodes, arg)->type >= 0
                             ? ir_type(F->tu->types, ir_node(nodes, arg)->type)->pointee
                             : -1;
          if (ann_own(&oa) && !oa.is_array && pt >= 0 && ir_type(F->tu->types, pt)->is_ptr)
            err(F, aloc, LENDLE_D_OwnerAsPlainPP, 2, place_name(F, v.addr),
                callee_name(F, sig->name, "the callee"));
        }
        if (known && ann_borrow(&pa) &&
            (i32s_get(&sig->plt, i) == F->T->s_static || !arena_param(F, sig, (int32_t)i)))
          check_lt_dest(F, i32s_get(&sig->plt, i), iset_union(A, isets_get(&argLoans, i), v.inner),
                        aloc, false, &v, NULL);
        // &p for a T ** (strtok_r's saveptr, strtol's end): the result may
        // point where p points, not at p itself
        lendle_id at = ir_node(nodes, arg)->type;
        if (v.has_addr && at >= 0 && ir_type(F->tu->types, at)->pointee >= 0 &&
            ir_type(F->tu->types, ir_type(F->tu->types, at)->pointee)->is_ptr)
          allPtrLoans = iset_union(A, allPtrLoans, v.inner);
        else
          allPtrLoans = iset_union(A, allPtrLoans, isets_get(&argLoans, i));
        if (known && ann_borrow(&pa))
          lt_union(A, &byLt, i32s_get(&sig->plt, i), isets_get(&argLoans, i));
        if (known)
          for (uint32_t j = 0; j < idlists_ref(&sig->pargs, i)->n; j++)
            lt_union(A, &byLt, idlist_get(idlists_ref(&sig->pargs, i), j), v.inner);
        // T *ref(a) *out: what *out points to comes in under a (not for
        // an out-only T *ref(a) *uninit out, which the callee doesn't read)
        if (known && i32s_get(&sig->ilt, i) != LT_NONE && !pa.is_uninit)
          lt_union(A, &byLt, i32s_get(&sig->ilt, i), v.inner);
        // region memory the callee is given: kept 'region parameters, and
        // what a struct argument reaches
        if (known && ann_borrow(&pa) && i32s_get(&sig->plt, i) == F->T->s_region)
          rgn = iset_union(A, rgn, region_loans(F, isets_get(&argLoans, i)));
        if (known && reaches_region(F, &pa))
          rgn = iset_union(A, rgn, region_loans(F, v.inner));
        // a struct that holds an arena (a context): the region memory the
        // callee allocates from it borrows the arena (f21)
        if (known && pa.is_ptr && pa.rec >= 0 && reaches_region(F, &pa) &&
            rec_has_arena(F, pa.rec, 0))
          lt_union(A, &byLt, F->T->s_region, arena_loans(F, v.inner));
        // memset(&s, 0, sizeof s): what it points to is zero now (its owned
        // fields NULL); they must not hold anything
        if (i == 0 && sig->builtin == B_MEMSET && na >= 2 &&
            (ir_node(nodes, ir_id(n->list, 2))->flags & LENDLE_F_NPC)) {
          int32_t q = -1;
          if (v.has_addr)
            q = v.addr;
          else if (v.has_place && (ann_own(&v.ann) || v.ann.kind == LENDLE_PK_MUT))
            q = p_deref(F, v.place);
          if (q >= 0)
            memset_zero(F, S, q, aloc);
          continue;
        }
        // the contract's effect on what the argument reaches (struct effect,
        // docs/core.md): checked against its precondition, then changed to
        // what it is when the effect happens (cond_effect adds the outcome
        // where it doesn't)
        struct effect ef = {{POST_NONE, POST_NONE}, PRE_NONE, {POST_NONE, POST_NONE}, false};
        if (known)
          ef = effects_get(&sig->eff, i);
        else if (mutDest)
          ef.post[0] = ef.post[1] = POST_KEEP;
        uint8_t post = eff_post(&ef, pa.when == LENDLE_WHEN_ERR ? ERR_SIDE : OK_SIDE);
        arg_effect(F, S, &v, &ef, post, aloc, true);
        continue;
      }
      if (known)
        for (uint32_t j = 0; j < idlists_ref(&sig->pargs, i)->n; j++)
          lt_union(A, &byLt, idlist_get(idlists_ref(&sig->pargs, i), j), v.inner);
      if (known && reaches_region(F, &pa))
        rgn = iset_union(A, rgn, region_loans(F, v.inner));
      // a struct by value: the pointers in it may be kept
      if (kp != KEEP_NONE)
        check_kept(F, iset_union(A, v.outer, v.inner), aloc, sig->name, !known);
      if (v.own_temp && F->reporting)
        err(F, aloc, LENDLE_D_OwnTempBorrowed, 1, callee_name(F, v.callee, ""), NULL);
    } while (0);
    *bools_at(&done, i) = true;
    if (cond)
      cond_effect(F, S, &none, &v, anns_ref(&sig->params, i), effects_ref(&sig->eff, i), site,
                  aloc);
  }
  ivec_truncate(&F->scope_skip, skip0);

  // A trusted callee (libc) given &p for a T ** parameter may store in p a
  // pointer into its other arguments (strtol's end, strtok_r's saveptr).
  // strtol's end points into its string (and is always set), strtok_r's
  // saveptr too, strsep's *stringp into what it pointed to
  if (direct && sig->out_i >= 0 && (uint32_t)sig->out_i < na) {
    int32_t s = sig->out_src;
    const struct iset *ls = s >= 0 && (uint32_t)s < na
                                ? iset_union(A, isets_get(&argLoans, s), absvals_ref(&av, s)->outer)
                                : NULL;
    out_store(F, S, absvals_at(&av, sig->out_i), ls, sig->builtin == B_STRTOL, 0, false,
              (lendle_loc)ir_id(n->list, 2 * sig->out_i + 1));
  }
  if (n->sig >= 0 && !sig->builtin &&
      (ir_sig(F->tu->sigs, n->sig)->system || ir_sig(F->tu->sigs, n->sig)->unsafe_file) &&
      !ir_sig(F->tu->sigs, n->sig)->annotated)
    for (uint32_t i = 0; i < na; i++) {
      int32_t arg = ir_id(n->list, 2 * i);
      lendle_id t = ir_node(nodes, arg)->type;
      if (!absvals_ref(&av, i)->has_addr || t < 0 || ir_type(F->tu->types, t)->pointee < 0 ||
          !ir_type(F->tu->types, ir_type(F->tu->types, t)->pointee)->is_ptr)
        continue;
      int32_t q = absvals_ref(&av, i)->addr;
      struct ann qa = place_ann(F, q);
      if (!ann_borrow(&qa) || qa.is_array)
        continue;
      const struct iset *ls = NULL;
      for (uint32_t j = 0; j < na; j++)
        if (j != i)
          ls =
              iset_union(A, ls, iset_union(A, isets_get(&argLoans, j), absvals_ref(&av, j)->outer));
      lunion(F, p_depth(F, q) == 0 ? &S->outer : &S->inner, p_root(F, q), ls);
      if (p_depth(F, q) == 0)
        vm_erase(&S->stl, p_root(F, q));
    }

  // two arguments of one call that conflict
  if (F->reporting)
    for (uint32_t i = 0; i < na; i++) {
      if (!bools_get(&createdMut, i))
        continue;
      for (uint32_t c = 0; c < ivecs_ref(&created, i)->n; c++) {
        struct loan L = loans_get(&F->loans, ivec_get(ivecs_at(&created, i), c));
        for (uint32_t j = 0; j < na; j++) {
          if (j == i)
            continue;
          // memmove's two pointers may overlap (Rust's copy_within)
          if (sig->builtin == B_MEMMOVE && i + j == 1)
            continue;
          // what the argument carries inside (a struct value's borrowed
          // fields, what *pp points to) counts too
          const struct iset *other =
              iset_union(A, isets_get(&argLoans, j), absvals_ref(&av, j)->outer);
          other = iset_union(A, other, absvals_ref(&av, j)->inner);
          // tied to argument i by a shared borrow (ref(bk)): a shared
          // borrow of what i points to may go along (f(&v, &v[0])); a
          // mutable one may not (the context-object rule)
          bool tied = direct && shared_tie(F, sig, j, i);
          bool hit = false;
          for (uint32_t k = 0; k < iset_size(other); k++) {
            struct loan M = loans_get(&F->loans, iset_get(other, k));
            if (tied && !M.mut)
              continue;
            if (M.place >= 0 && overlap(F, M.place, L.place) &&
                !through_ref(F, M.place, p_depth(F, M.place))) {
              if (err(F, (lendle_loc)ir_id(n->list, 2 * j + 1),
                      bools_get(&createdMut, j) && M.mut ? LENDLE_D_ArgMutTwice
                                                         : LENDLE_D_ArgMutShared,
                      1, place_name(F, L.place), NULL))
                note(F, L.loc, LENDLE_N_BorrowHere, 1, place_name(F, L.place));
              hit = true;
              break;
            }
          }
          if (hit)
            break;
        }
      }
    }

  // regions
  if (sig->mark) {
    int32_t r = region_id_for(F, e);
    ivec_push(A, &S->regions, r);
    res.marks = iset_add(A, res.marks, r);
  }
  if (sig->release) {
    const struct iset *ms = NULL;
    for (uint32_t i = 0; i < na; i++)
      ms = iset_union(A, ms, absvals_ref(&av, i)->marks);
    if (!iset_size(ms)) {
      err(F, n->loc, LENDLE_D_RegionUnknown, 1, callee_name(F, sig->name, ""), NULL);
    } else {
      uint32_t idx = S->regions.n;
      for (uint32_t k = 0; k < S->regions.n; k++)
        if (iset_has(ms, ivec_get(&S->regions, k))) {
          idx = k;
          break;
        }
      if (idx == S->regions.n) {
        err(F, n->loc, LENDLE_D_RegionAlreadyReleased, 1, callee_name(F, sig->name, ""), NULL);
      } else {
        if (F->reporting) {
          uint32_t ns = in_scope(F, S);
          for (uint32_t k = 0; k < ns; k++) {
            struct loan L = loans_get(&F->loans, ivec_get(&F->scope_loan, k));
            bool popped = false;
            for (uint32_t q = idx; q < S->regions.n; q++)
              if (ivec_get(&S->regions, q) == L.region)
                popped = true;
            if (L.region >= 0 && popped && ivec_get(&F->scope_var, k) >= 0) {
              int32_t holder = ivec_get(&F->scope_var, k);
              if (err(F, n->loc, LENDLE_D_RegionReleased, 1, var_name(F, holder), NULL)) {
                note(F, L.loc, LENDLE_N_AllocHere, 0, NULL);
                lendle_loc u = later_use(F, holder);
                if (u)
                  note(F, u, LENDLE_N_UsedLater, 0, NULL);
              }
              break;
            }
          }
        }
        ivec_truncate(&S->regions, idx);
      }
    }
  }

  // region memory flowing into mut parameters whose pointee reaches a
  // 'region field (set_name(&x, cg_sprintf(...))): memory of a region
  // opened here can't go where the caller can see it
  // The callee's own 'region is the caller's current region (as for a
  // result or an out-parameter), so it may also fill them with memory it
  // allocates itself (person_set(&x, "ada") storing cg_strdup(..)) (h42).
  for (uint32_t i = 0; i < na && direct && i < sig->np; i++) {
    struct ann pa = anns_get(&sig->params, i);
    if (!pa.is_ptr || pa.pointee_const || pa.kind == LENDLE_PK_REF || !reaches_region(F, &pa))
      continue;
    int32_t owner = absvals_ref(&av, i)->has_addr ? p_root(F, absvals_ref(&av, i)->addr)
                                                  : absvals_ref(&av, i)->inner_owner;
    if (owner < 0)
      continue;
    const struct iset *ri = iset_add(A, rgn, current_region_loan(F, S, e));
    lunion(F, &S->inner, owner, ri);
    bool visible = absvals_ref(&av, i)->has_addr
                       ? visible_place(F, S, absvals_ref(&av, i)->addr)
                       : is_param(F, owner) && absvals_ref(&av, i)->has_place &&
                             absvals_ref(&av, i)->place == owner;
    if (visible && F->reporting)
      check_region(F, ri, (lendle_loc)ir_id(n->list, 2 * i + 1), true);
  }

  // a callee that stores into a ref(region) global (its own 'region, which
  // is the current region here): a region opened in this function would
  // outlive what the global points to (h56)
  if (direct && sig->region_global && S->regions.n && F->reporting)
    check_region(F, iset_one(A, current_region_loan(F, S, e)), n->loc, true);

  // An owned result that out-parameters borrow from (ref(return)): a
  // loan standing for it, which becomes a borrow of where it is stored
  // (assign, decl_stmt: res_bind). Nowhere else can be followed.
  int32_t rl = -1;
  if (direct && sig->ret_tied && ann_own(&sig->ret)) {
    rl = mk_res_loan(F, e, sig->ret_tie_mut);
    lt_union(A, &byLt, F->T->s_return, iset_one(A, rl));
    if (F->reporting && !u8s_get(&F->res_dest, e))
      err(F, n->loc, LENDLE_D_ResultNotStored, 2, callee_name(F, sig->name, ""),
          "an out-parameter");
  }

  // loans flowing into mut parameters whose pointee carries a lifetime
  for (uint32_t i = 0; i < na && direct && i < sig->np; i++) {
    struct ann pa = anns_get(&sig->params, i);
    if (!pa.is_ptr || pa.pointee_const || idlists_ref(&sig->pargs, i)->n == 0)
      continue;
    if (pa.kind == LENDLE_PK_REF)
      continue;
    int32_t owner = absvals_ref(&av, i)->has_addr ? p_root(F, absvals_ref(&av, i)->addr)
                                                  : absvals_ref(&av, i)->inner_owner;
    if (owner < 0)
      continue;
    const struct iset *got = NULL, *gotr = NULL;
    // (what the struct already held isn't stored by the call: inner loans
    // are by variable, so its 'region fields' loans are among them)
    const struct iset *before = vm_get(&S->inner, owner);
    for (uint32_t j = 0; j < idlists_ref(&sig->pargs, i)->n; j++) {
      lendle_id x = idlist_get(idlists_ref(&sig->pargs, i), j);
      if (lt_ownp(x))
        continue;
      for (uint32_t k = 0; k < byLt.n; k++)
        if (ltmap_ref(&byLt, k)->lt == x) {
          lunion(F, &S->inner, owner, ltmap_ref(&byLt, k)->set);
          if (x == F->T->s_region)
            gotr = iset_union(A, gotr, ltmap_ref(&byLt, k)->set);
          else
            got = iset_union(A, got, ltmap_ref(&byLt, k)->set);
        }
    }
    // into a struct the caller can see (view_set(v, s) with v a
    // parameter): checked like a store of those borrows into it. What
    // came in under 'region is checked by the region rules above, except
    // for the struct's own 'region placeholder; under another lifetime,
    // region memory is checked here like any borrow (h45).
    int32_t q = absvals_ref(&av, i)->has_addr ? absvals_ref(&av, i)->addr
                : absvals_ref(&av, i)->has_place && absvals_ref(&av, i)->ann.is_ptr &&
                        !absvals_ref(&av, i)->derived
                    ? p_deref(F, absvals_ref(&av, i)->place)
                    : -1;
    if (q >= 0 && F->reporting)
      for (uint32_t k = 0; k < iset_size(gotr); k++)
        if (!region_loan(F, iset_get(gotr, k)))
          got = iset_add(A, got, iset_get(gotr, k));
    if (q >= 0 && F->reporting && iset_size(before)) {
      const struct iset *fresh = NULL;
      for (uint32_t k = 0; k < iset_size(got); k++)
        if (!loan_covered(F, before, iset_get(got, k)))
          fresh = iset_add(A, fresh, iset_get(got, k));
      got = fresh;
    }
    if (q >= 0 && F->reporting && iset_size(got)) {
      struct LT(absval, r) x = av_unknown();
      x.inner = got;
      struct ann qa = place_ann(F, q);
      check_store_escape(F, q, &qa, NULL, &x, (lendle_loc)ir_id(n->list, 2 * i + 1));
    }
  }

  // T *ref(a) *out (or an unannotated T ** of a checked callee): the
  // pointer the argument points to may now hold what the callee was given
  // under a, or its old value (Rust's &mut &'a T: its lifetime takes in
  // both). Under 'region, the caller's current region, as for a result.
  for (uint32_t i = 0; i < na && direct && i < sig->np; i++) {
    lendle_id x = i32s_get(&sig->ilt, i);
    struct ann pa = anns_get(&sig->params, i);
    if (x == LT_NONE || pa.pointee_const || pa.kind == LENDLE_PK_REF)
      continue;
    // (an in-only array of cursors into a buffer the callee takes: the
    // callee can't put anything there that outlives the call)
    if (lt_ownp(x) && !bools_get(&sig->inout, i))
      continue;
    const struct iset *ls = NULL;
    if (x != F->T->s_static) {
      ls = lt_get(A, &byLt, x);
      if (sig_region_outlives(F, sig, x))
        ls = iset_add(A, ls, current_region_loan(F, S, e));
      if (x == F->T->s_region && S->regions.n)
        ls = iset_add(A, ls, mk_region_loan(F, e, ivec_get(&S->regions, S->regions.n - 1)));
      else if (x == F->T->s_region && !iset_size(ls))
        ls = iset_one(A, mk_base_region_loan(F, e));
    }
    // T *ref(a) *uninit out: always set (unless its effect depends on the
    // status), so the old value is gone
    // (on_ok: only on success, which a test of the status tells apart)
    // (ref(x, return): in/out, rewritten to point into the result, or into
    // the buffer it came in with when that is what is returned)
    bool strong = (pa.is_uninit && pa.when == LENDLE_WHEN_ALWAYS) || bools_get(&sig->inout, i);
    uint8_t cs = pa.is_uninit && pa.when != LENDLE_WHEN_ALWAYS ? site : 0;
    out_store(F, S, absvals_at(&av, i), ls, strong, cs, pa.when == LENDLE_WHEN_OK,
              (lendle_loc)ir_id(n->list, 2 * i + 1));
  }

  call_forget_reached(F, S, n);

  // result
  res.callee = sig->name;
  res.rloan = rl;
  struct ann r = sig->ret;
  res.ann = r;
  if (r.is_ptr) {
    if (r.kind == LENDLE_PK_OWN) {
      res.k = V_OWN;
      res.own_temp = true;
      // the contract's promise about the memory (return_stmt holds a
      // checked body to it)
      res.fresh = sig->ret_mem == RM_FRESH;
      // A 'void *own' result from a call that was given no owner (every
      // own parameter got NULL, or it has none) is new memory: a user's
      // allocator, xmalloc(n) or xrealloc(NULL, n), like malloc.
      if (direct && sig->ret_mem == RM_UNLESS_GIVEN) {
        bool given = false;
        for (uint32_t i = 0; i < na && i < sig->np; i++)
          if (ann_own(anns_ref(&sig->params, i)) &&
              !(ir_node(nodes, ir_id(n->list, 2 * i))->flags & LENDLE_F_NPC))
            given = true;
        res.fresh = !given;
      }
      res.zeroed = sig->ret_mem == RM_ZEROED;
      if (sig->builtin == B_REALLOC && sig->take >= 0 && (uint32_t)sig->take < na)
        res.inner = absvals_ref(&av, sig->take)->inner; // the block keeps what was stored in it
      for (uint32_t j = 0; j < sig->rargs.n; j++) {
        res.inner =
            iset_union(A, res.inner, lt_get_implied(A, sig, &byLt, idlist_get(&sig->rargs, j)));
        if (sig_region_outlives(F, sig, idlist_get(&sig->rargs, j)))
          res.inner = iset_add(A, res.inner, current_region_loan(F, S, e));
      }
    } else if (ann_borrow(&r)) {
      res.k = V_BORROW;
      res.outer = lt_get_implied(A, sig, &byLt, sig->rlt);
      if (sig_region_outlives(F, sig, sig->rlt))
        res.outer = iset_add(A, res.outer, current_region_loan(F, S, e));
      if (sig->rlt == F->T->s_region && S->regions.n)
        res.outer =
            iset_add(A, res.outer, mk_region_loan(F, e, ivec_get(&S->regions, S->regions.n - 1)));
      else if (sig->rlt == F->T->s_region && !iset_size(res.outer))
        res.outer = iset_one(A, mk_base_region_loan(F, e));
      for (uint32_t j = 0; j < sig->rargs.n; j++) {
        res.inner =
            iset_union(A, res.inner, lt_get_implied(A, sig, &byLt, idlist_get(&sig->rargs, j)));
        if (sig_region_outlives(F, sig, idlist_get(&sig->rargs, j)))
          res.inner = iset_add(A, res.inner, current_region_loan(F, S, e));
      }
      // T *ref(a) *mut(b) result: what it points to holds borrows of a
      if (sig->rilt != LT_NONE && sig->rilt != F->T->s_static && sig->rilt != F->T->s_region)
        res.inner = iset_union(A, res.inner, lt_get_implied(A, sig, &byLt, sig->rilt));
    } else if (direct && sig->builtin == B_NULLOWN && (uint32_t)sig->null_own < na &&
               (ir_node(nodes, ir_id(n->list, 2 * (uint32_t)sig->null_own))->flags &
                LENDLE_F_NPC)) {
      // realpath(path, NULL): a new string, the caller's to free
      res.k = V_OWN;
      res.own_temp = true;
      res.ann.kind = LENDLE_PK_OWN;
    } else {
      res.k = V_RAW;
      res.outer = allPtrLoans;
      for (uint32_t i = 0; i < na; i++)
        res.outer = iset_union(A, res.outer, absvals_ref(&av, i)->outer);
      // strtok_r(s, delim, &save), strsep(&s, delim): into the string,
      // not the delimiters
      if (sig->builtin == B_STRTOK && sig->out_i >= 0 && (uint32_t)sig->out_i < na) {
        int32_t s = sig->out_src;
        res.outer = absvals_ref(&av, sig->out_i)->inner;
        if (s >= 0 && (uint32_t)s < na)
          res.outer = iset_union(
              A, res.outer, iset_union(A, isets_get(&argLoans, s), absvals_ref(&av, s)->outer));
      }
    }
  } else if (sig->rargs.n || struct_owns(F, &r)) {
    res.k = V_SCALAR;
    res.own_struct = struct_owns(F, &r);
    for (uint32_t j = 0; j < sig->rargs.n; j++) {
      lendle_id x = idlist_get(&sig->rargs, j);
      const struct iset *got = lt_get(A, &byLt, x);
      res.inner = iset_union(A, res.inner, got);
      if (sig_region_outlives(F, sig, x))
        res.inner = iset_add(A, res.inner, current_region_loan(F, S, e));
      if (x == F->T->s_region && S->regions.n)
        res.inner =
            iset_add(A, res.inner, mk_region_loan(F, e, ivec_get(&S->regions, S->regions.n - 1)));
      else if (x == F->T->s_region && !iset_size(got))
        res.inner = iset_add(A, res.inner, mk_base_region_loan(F, e));
    }
  } else {
    res.k = V_SCALAR;
  }

  // a raw result carries no loan
  if (direct && ann_raw(&r)) {
    res.outer = res.inner = NULL;
    res.rawp = true;
  }
  // what the result reaches may be memory of the callee's 'region: the
  // current region here (pr mk(void) { pr x = {cg_sprintf("a")}; ... })
  if (direct && reaches_region(F, &r))
    res.inner = iset_add(A, res.inner, current_region_loan(F, S, e));

  if ((res.own_temp || res.own_struct) && (n->flags & LENDLE_F_DISCARDED))
    err(F, n->loc, LENDLE_D_OwnTempDiscarded, 1, callee_name(F, sig->name, ""), NULL);
  if (site)
    res.status = iset_one(A, site);
  // memcpy(dst, src, n) out of a shared borrow into a struct with owners:
  // as *dst = *src (f25), its owned fields are copies, not owners
  if (direct && sig->ret_arg0 == RA_COPY && na >= 2) {
    const struct LT(absval, r) *a0 = absvals_ref(&av, 0);
    int32_t q = a0->has_addr ? a0->addr
                : a0->has_place && a0->ann.is_ptr && !a0->derived ? p_deref(F, a0->place) : -1;
    int32_t sp = absvals_ref(&av, 1)->has_addr ? absvals_ref(&av, 1)->addr
                 : absvals_ref(&av, 1)->has_place && absvals_ref(&av, 1)->ann.is_ptr &&
                         !absvals_ref(&av, 1)->derived
                     ? p_deref(F, absvals_ref(&av, 1)->place)
                     : -1;
    if (q >= 0 && sp >= 0 && shared_behind(F, sp)) {
      struct ann qa = place_ann(F, q);
      if (!qa.is_ptr && !qa.is_array && struct_owns(F, &qa)) {
        erase_sub(F, S, q);
        set_fields(F, S, q, qa.rec, UNINIT | COPIED, n->loc, 0, false);
      }
    }
  }
  // memcpy(p, s, n) is p (f24): the argument's value, as if written alone
  if (direct && sig->ret_arg0 && na >= 1 && absvals_ref(&av, 0)->ann.is_ptr &&
      !(n->flags & LENDLE_F_DISCARDED))
    return absvals_get(&av, 0);
  return res;
}

// Whether returning node A is a success or a failure of this function
// (OUT_*), or the status of call site s with the same idea of success
// (-s: `return g(&x);`, `rc = g(&x); return rc;`).
lifetimes(r) static int32_t ret_outcome(struct LT(fa, r) *F, const struct LT(state, r) *S,
                                        int32_t a) {
  const struct lendle_node *rn = ir_node(F->nodes, a);
  if (rn->flags & LENDLE_F_ICONST)
    return self_outcome(F, LENDLE_REL_EQ, rn->ival);
  // a count (an unsigned value, converted): under ok_unless(-1), a success
  // (f11)
  if (rn->flags & LENDLE_F_NONNEG) {
    struct rset nn = {false, 0, INT64_MAX};
    uint8_t o = status_outcome(nn, F->self->ok_rel, F->self->ok_k);
    if (o != OUT_UNKNOWN)
      return o;
  }
  struct LT(absval, r) v = val(F, a);
  if (v.k == V_NULL)
    return self_outcome(F, LENDLE_REL_EQ, 0);
  if (v.okc)
    return v.okc;
  if (F->self->ret.is_ptr && v.has_place && ann_own(&v.ann) && !v.derived &&
      lookup_own(F, S, v.place).bits == NUL)
    return self_outcome(F, LENDLE_REL_EQ, 0);
  if (iset_size(v.status) == 1 && is_konst(iset_get(v.status, 0)))
    return self_outcome(F, LENDLE_REL_EQ, konst_val(iset_get(v.status, 0)));
  // a pointer known not to be NULL: a string literal, &x, an array
  if (F->self->ret.is_ptr) {
    int32_t x = a;
    while (x >= 0 && (ir_node(F->nodes, x)->kind == LENDLE_N_ICAST ||
                      ir_node(F->nodes, x)->kind == LENDLE_N_ECAST ||
                      ir_node(F->nodes, x)->kind == LENDLE_N_FULL))
      x = ir_node(F->nodes, x)->a;
    if ((x >= 0 && ir_node(F->nodes, x)->kind == LENDLE_N_STRING) || (v.has_addr && !v.derived))
      return self_outcome(F, LENDLE_REL_NE, 0);
  }
  // (a flag holds a test of a status, not the status: f12)
  int32_t r = a;
  while (r >= 0 && (ir_node(F->nodes, r)->kind == LENDLE_N_ICAST ||
                    ir_node(F->nodes, r)->kind == LENDLE_N_FULL))
    r = ir_node(F->nodes, r)->a;
  bool flag = r >= 0 && ir_node(F->nodes, r)->kind == LENDLE_N_VAR &&
              ir_node(F->nodes, r)->var >= 0 && u8s_get(&F->flag_rel, ir_node(F->nodes, r)->var);
  if (!flag && iset_size(v.status) == 1 && iset_get(v.status, 0) != 0) {
    int32_t x = iset_get(v.status, 0);
    int32_t site = x > 0 ? x : decided_site(x);
    const struct LT(sig, r) *cs = site_sig(F, site);
    if (cs->ok_rel == F->self->ok_rel && cs->ok_k == F->self->ok_k)
      return x > 0 ? -site : decided_out(x);
  }
  return OUT_UNKNOWN;
}

// The owned pointer place a borrow of place P goes through (o->buf[i]:
// o->buf), or -1.
lifetimes(r) static int32_t owned_base(const struct LT(fa, r) *F, int32_t p) {
  uint32_t n = p_depth(F, p);
  for (uint32_t k = 0; k < n; k++)
    if (p_proj(F, p, k) == PK_DEREF) {
      int32_t b = p_prefix(F, p, k);
      struct ann a = place_ann(F, b);
      return ann_own(&a) && !a.is_array ? b : -1;
    }
  return -1;
}

// At a return of V: what each ref(return) out-parameter points to borrows
// from V (a borrow of memory V owns, or the result of a call V is) and
// nothing else an owner here owns.
lifetimes(r) static void check_retout(struct LT(fa, r) *F, const struct LT(state, r) *S,
                                      const struct LT(absval, r) *v, lendle_loc loc) {
  if (!F->reporting)
    return;
  for (uint32_t i = 0; i < F->retout.n; i++) {
    int32_t pv = ivec_get(&F->retout, i);
    const struct iset *ls = vm_get(&S->inner, pv);
    for (uint32_t k = 0; k < iset_size(ls); k++) {
      struct loan L = loans_get(&F->loans, iset_get(ls, k));
      const char *what = NULL;
      if (L.param == RES_LOAN) {
        if (v->rloan != iset_get(ls, k))
          what = "the result of a call";
      } else if (L.place >= 0) {
        int32_t b = owned_base(F, L.place);
        if (b < 0)
          continue;
        bool in = v->has_place && !v->derived &&
                  (b == v->place || canon(F, S, b) == canon(F, S, v->place));
        if (!in)
          what = place_name(F, b);
      }
      if (what) {
        struct LT(sbuf, r) nm = {NULL, 0, 0};
        sb_add(F->A, &nm, "*");
        sb_add(F->A, &nm, var_name(F, pv));
        if (err(F, loc, LENDLE_D_OutNotResult, 2, nm.s, what))
          note(F, L.loc, LENDLE_N_BorrowHere, 1, what);
        break;
      }
    }
  }
}

lifetimes(r) static void return_stmt(struct LT(fa, r) *F, struct LT(state, r) *S,
                                     int32_t e) {
  struct lendle_nodes nodes = F->nodes;
  const struct lendle_node *n = ir_node(nodes, e);
  if (n->a < 0)
    return;
  if (F->self->status && F->cur_block >= 0)
    *i32s_at(&F->ret_out, F->cur_block) = ret_outcome(F, S, n->a);
  // ok_unless(-1): the status is -1 or not negative (status_outcome)
  if (F->reporting && F->self->ok_rel == LENDLE_REL_NE && F->self->ok_k < 0 &&
      (ir_node(nodes, n->a)->flags & LENDLE_F_ICONST) && ir_node(nodes, n->a)->ival < 0 &&
      ir_node(nodes, n->a)->ival != F->self->ok_k) {
    char buf[32];
    snprintf(buf, sizeof buf, "%lld", (long long)ir_node(nodes, n->a)->ival);
    err(F, n->loc, LENDLE_D_StatusConvention, 2, ir_str(F->tu->strs, F->fn->name), buf);
  }
  struct LT(absval, r) v = val(F, n->a);
  const struct LT(sig, r) *self = F->self;
  struct ann r = self->ret;
  // Owned memory (a fresh allocation, or an owned local) returned through
  // an unannotated result, which is a borrow by default: say to write own,
  // and count it as moved, not leaked. (Returning an owned field through a
  // borrowed struct is a borrow of it, as usual.) When
  // the result couldn't be inferred at all, the declaration's error
  // already says so.
  if ((self->ret_inferred || self->ret_fail) &&
      (v.own_temp ||
       (v.has_place && p_depth(F, v.place) == 0 && ann_own(&v.ann) && !v.derived))) {
    if (!self->ret_fail)
      err(F, n->loc, LENDLE_D_ReturnOwnNeedsOwn, 1, ir_str(F->tu->strs, F->fn->name), NULL);
    struct dest d = {DEST_RETURN, -1};
    flow_own(F, S, &v, d, n->loc);
    return;
  }
  if (ann_own(&r)) {
    // The contract's promise about the memory (sig->ret_mem), which
    // callers rely on: fresh memory's owned fields hold nothing (alloc_like,
    // or 'void *own', which callers take for fresh memory when they gave
    // it no owner); zeroed memory is zero (zalloc_like).
    bool void_ret = void_own(F, ir_sig(F->tu->sigs, F->fn->sig)->ret);
    if (F->reporting && (self->ret_mem == RM_FRESH || self->ret_mem == RM_ZEROED || void_ret) &&
        v.has_place && ann_own(&v.ann) && !v.ann.is_array && v.ann.rec >= 0 &&
        rec_has_own(F, v.ann.rec, 0)) {
      int32_t held = field_with(F, S, p_deref(F, v.place), v.ann.rec,
                                self->ret_mem == RM_ZEROED ? INIT | UNKNOWN | MOVED | FREED | UNINIT
                                                           : INIT | UNKNOWN, 0);
      if (held >= 0 && void_ret)
        err(F, n->loc, LENDLE_D_VoidOwnFields, 2, place_name(F, v.place), place_name(F, held));
      else if (held >= 0 && self->ret_mem == RM_FRESH)
        err(F, n->loc, LENDLE_D_AllocFields, 2, ir_str(F->tu->strs, F->fn->name), "alloc_like");
      else if (held >= 0)
        err(F, n->loc, LENDLE_D_ZallocNotZero, 1, ir_str(F->tu->strs, F->fn->name), NULL);
    }
    if (F->reporting && self->ret_mem == RM_ZEROED && v.k != V_NULL && !v.zeroed &&
        !(v.has_place && p_depth(F, v.place) == 0 && !v.derived &&
          ivec_has_sorted(&S->zeroed, v.place)))
      err(F, n->loc, LENDLE_D_ZallocNotZero, 1, ir_str(F->tu->strs, F->fn->name), NULL);
    struct dest d = {DEST_RETURN, -1};
    F->moving_fresh = self->ret_mem == RM_FRESH || self->ret_mem == RM_ZEROED || void_ret;
    // ref(return) out-parameters: what they point to must be inside what
    // is returned, which goes to the caller with them
    uint32_t skip0 = F->scope_skip.n;
    if (F->retout.n) {
      check_retout(F, S, &v, n->loc);
      for (uint32_t i = 0; i < F->retout.n; i++)
        ivec_push(F->A, &F->scope_skip, ivec_get(&F->retout, i) * 2 + 1);
    }
    flow_own(F, S, &v, d, n->loc);
    ivec_truncate(&F->scope_skip, skip0);
    F->moving_fresh = false;
    // struct LT(lexer, a) *own: what the object holds must live for 'a
    if (self->rargs.n)
      check_return_loans(F, v.inner, self->rargs, n->loc, true);
    return;
  }
  if (ann_raw(&r)) {
    // a raw result: no loan to check, nothing moves out (an owner returned
    // as raw stays this function's, and leaks if nothing else frees it)
    if (v.own_temp)
      err(F, n->loc, LENDLE_D_OwnTempDiscarded, 1, callee_name(F, v.callee, ""), NULL);
    return;
  }
  if (ann_borrow(&r)) {
    const struct iset *ls = flow_borrow(F, S, &v, r.kind == LENDLE_PK_MUT, e, n->loc, NULL);
    lendle_id rlt = self->rlt;
    check_return_loans(F, ls, idlist_one(&rlt), n->loc, true);
    return;
  }
  if (struct_owns(F, &r))
    move_struct(F, S, &v, -1, r.rec, n->loc);
  const struct iset *ls = iset_union(F->A, v.inner, v.outer);
  if (self->rargs.n) {
    check_return_loans(F, ls, self->rargs, n->loc, true);
  } else if (r.rec >= 0 && !r.is_ptr && !r.is_array) {
    // a struct with no lifetimes (a system struct's unannotated pointers)
    // can't take this function's locals out with it
    const struct iset *locals = NULL;
    for (uint32_t k = 0; k < iset_size(ls); k++) {
      struct loan L = loans_get(&F->loans, iset_get(ls, k));
      if (L.param < 0 && L.region < 0 && L.place >= 0 && !is_param(F, p_root(F, L.place)) &&
          !p_has_deref(F, L.place))
        locals = iset_add(F->A, locals, iset_get(ls, k));
    }
    check_return_loans(F, locals, (struct idlist){0}, n->loc, true);
  }
}

// p++ / p += n on an owner: it would no longer be what malloc returned
// (Rust can't advance a Box at all).
lifetimes(r) static void own_arith(struct LT(fa, r) *F, int32_t p, lendle_loc loc) {
  struct ann a = place_ann(F, p);
  if (ann_own(&a) && !a.is_array)
    err(F, loc, LENDLE_D_OwnArith, 1, place_name(F, p), NULL);
}

// An owned call result that an operator uses up (strdup(s)[0],
// malloc(n) == NULL, new()->field) is held by nothing afterwards.
lifetimes(r) static void temp_used_up(struct LT(fa, r) *F, int32_t operand, lendle_loc loc) {
  struct LT(absval, r) v = val(F, operand);
  if (v.own_temp && F->reporting)
    err(F, loc, LENDLE_D_OwnTempDiscarded, 1, callee_name(F, v.callee, ""), NULL);
}

// f().x, with f returning a struct that owns pointers: the struct is
// dropped there, so its other owned fields leak (C has no destructor to
// free them), and x, if owned, is an owned temporary that whatever takes
// it must free (as with a call returning `own`).
lifetimes(r) static void temp_struct_field(struct LT(fa, r) *F, int32_t e,
                                           struct LT(absval, r) *v) {
  const struct lendle_node *n = ir_node(F->nodes, e);
  struct LT(absval, r) b = val(F, n->a);
  struct ann ba = node_ann(F, n->a);
  if (!b.own_struct || ba.rec < 0 || ba.is_ptr)
    return;
  const struct lendle_record *R = ir_record(F->tu->records, ba.rec);
  if (!R->has_def || R->is_union)
    return;
  bool others = false;
  for (uint32_t i = 0; i < R->fields.n; i++) {
    int32_t f = ir_id(R->fields, i);
    struct ann fa = type_ann(F, ir_field(F->tu->fields, f)->type);
    if (f != n->field && (ann_own(&fa) || struct_owns(F, &fa)))
      others = true;
  }
  if (others && F->reporting)
    err(F, n->loc, LENDLE_D_OwnTempDiscarded, 1, callee_name(F, b.callee, ""), NULL);
  struct ann xa = node_ann(F, e);
  if (ann_own(&xa) && !xa.is_array) {
    v->k = V_OWN;
    v->own_temp = true;
    v->callee = b.callee;
  }
}

// The storage named by a field, element or dereference that isn't a
// place (it is reached through a call result or another temporary, as in
// get(x)->f, &at(v, i)->f, f(x)[i]): its address borrows what the base
// pointer borrows (outer), and what it holds carries the base's inner
// loans. A struct value base (f(x).f) carries both.
lifetimes(r) static struct LT(absval, r) temp_storage(struct LT(fa, r) *F, int32_t e) {
  const struct lendle_node *n = ir_node(F->nodes, e);
  struct LT(absval, r) b = val(F, n->a);
  struct LT(absval, r) v = av_unknown();
  v.outer = b.outer;
  v.inner = b.inner;
  if (n->kind == LENDLE_N_MEMBER && n->op == 0)
    v.inner = iset_union(F->A, v.inner, b.outer);
  return v;
}


// A call, with the loans its arguments hold counted as in scope while it
// runs: in f(sb_view(b), b) the view lives until f returns, so b can't be
// moved meanwhile, and in f(sb_view(b), sb_append(b, s)) nor mutated by a
// later argument (Rust evaluates arguments left to right and holds each
// until the call; C's order is unspecified, which is no safer).
lifetimes(r) static struct LT(absval, r) call_held(struct LT(fa, r) *F,
                                                   struct LT(state, r) *S, int32_t e) {
  if (!F->reporting)
    return call(F, S, e);
  struct lendle_nodes nodes = F->nodes;
  const struct iset *saved = F->held, *saved_own = F->held_own;
  lendle_loc saved_loc = F->held_loc;
  const struct iset *h = NULL, *mine = NULL;
  lendle_loc at = ir_node(nodes, e)->loc;
  // its own arguments
  for (uint32_t i = 0; 2 * i < ir_node(nodes, e)->list.n; i++) {
    struct LT(absval, r) w = val(F, ir_id(ir_node(nodes, e)->list, 2 * i));
    mine = iset_union(F->A, mine, w.outer);
  }
  // the arguments before it in the calls it is an argument of
  for (int32_t x = e; i32s_get(&F->call_parent, x) >= 0; x = i32s_get(&F->call_parent, x)) {
    int32_t c = i32s_get(&F->call_parent, x);
    for (uint32_t j = 0; j < u32s_get(&F->call_arg, x); j++) {
      struct LT(absval, r) w = val(F, ir_id(ir_node(nodes, c)->list, 2 * j));
      if (iset_size(w.outer))
        at = ir_node(nodes, c)->loc;
      h = iset_union(F->A, h, w.outer);
    }
  }
  F->held = h;
  F->held_own = mine;
  F->held_loc = at;
  struct LT(absval, r) v = call(F, S, e);
  F->held = saved;
  F->held_own = saved_own;
  F->held_loc = saved_loc;
  return v;
}

lifetimes(r) static void stmt(struct LT(fa, r) *F, struct LT(state, r) *S,
                              int32_t e) {
  struct lendle_nodes nodes = F->nodes;
  const struct lendle_node *n = ir_node(nodes, e);
  const struct arena *A = F->A;
  if (n->kind == LENDLE_N_DECL) {
    decl_stmt(F, S, e);
    return;
  }
  if (n->kind == LENDLE_N_RETURN) {
    return_stmt(F, S, e);
    return;
  }
  struct LT(absval, r) v = av_unknown();
  switch (n->kind) {
  case LENDLE_N_ICAST:
    switch (n->op) {
    case LENDLE_C_LTOR:
      v = read_place(F, S, e);
      break;
    case LENDLE_C_DECAY: {
      int32_t p = place_of(F, S, n->a);
      if (p >= 0) {
        v.k = V_BORROW;
        v.has_addr = true;
        v.decayed = true;
        v.addr = p;
        v.inner = vm_get(&S->inner, p_root(F, p));
        v.inner_owner = p_root(F, p);
      } else {
        v = val(F, n->a);
        if (ir_node(nodes, n->a)->kind == LENDLE_N_STRING)
          v.k = V_BORROW;
        else {
          v.untracked = untracked_why(F, n->a, false);
          if (!v.untracked)
            v.untracked = UT_OTHER;
        }
      }
      break;
    }
    case LENDLE_C_NULL:
      v.k = V_NULL;
      break;
    case LENDLE_C_FUNC:
      break;
    default:
      v = val(F, n->a);
      if (n->op == LENDLE_C_PTRTOINT || n->op == LENDLE_C_PTRTOBOOL) {
        temp_used_up(F, n->a, n->loc);
        v.k = V_SCALAR;
        v.has_place = false;
      }
    }
    break;
  case LENDLE_N_ECAST: {
    v = val(F, n->a);
    if (n->op == LENDLE_C_NULL)
      v.k = V_NULL;
    // (T *raw)owner gives the owner up to raw links (Rust's Box::into_raw,
    // f30): it is moved, and what it points to is no longer this
    // function's to free; taking it back is `unsafe T *own o = r;`
    struct ann ca = type_ann(F, n->type);
    if (ann_raw(&ca) && !ca.is_array && v.k != V_NULL) {
      if (v.has_place && ann_own(&v.ann) && !v.ann.is_array && !v.derived && v.arm_a < 0)
        do_move(F, S, v.place, n->loc, false);
      v = av_unknown(); // (an owned temporary too: given up)
      v.k = V_RAW;
      v.ann = ca;
      v.rawp = true;
    }
    break;
  }
  case LENDLE_N_UNARY:
    if (n->op == LENDLE_U_ADDR) {
      int32_t p = place_of(F, S, n->a);
      if (p >= 0) {
        int32_t root = p_root(F, p);
        v.k = V_BORROW;
        v.has_addr = true;
        v.addr = p;
        v.inner = vm_get(&S->inner, root);
        if (p_depth(F, p) == 0)
          v.inner = iset_union(A, v.inner, vm_get(&S->outer, root));
        v.inner_owner = root;
      } else {
        if (storage_node(ir_node(nodes, n->a))) {
          struct LT(absval, r) t = val(F, n->a);
          v.k = V_BORROW;
          v.outer = t.outer;
          v.inner = t.inner;
        }
        v.untracked = untracked_why(F, n->a, false);
        if (!v.untracked)
          v.untracked = UT_OTHER;
      }
    } else if (n->op == LENDLE_U_INCDEC) {
      repoint_check(F, e);
      int32_t p = place_of(F, S, n->a);
      if (p >= 0) {
        own_arith(F, p, n->loc);
        own_use(F, S, p, n->loc, false, false);
        if (through_ref(F, p, p_depth(F, p)))
          err(F, n->loc, LENDLE_D_AssignThroughRef, 1, place_name(F, p), NULL);
        access(F, S, p, A_WRITE, n->loc, -1);
        via_changed(F, S, p); // (p++, p += n: re-pointed)
        if (p_depth(F, p) == 0) {
          v.outer = vm_get(&S->outer, p_root(F, p)); // p++ on a borrow keeps its loans
          vm_erase(&S->status, p_root(F, p));
          vm_erase(&S->okv, p_root(F, p));
        }
      }
      v.k = V_SCALAR;
    } else if (n->op != LENDLE_U_DEREF) {
      v.k = V_SCALAR;
    } else if (place_of(F, S, e) < 0) {
      temp_used_up(F, n->a, n->loc);
      v = temp_storage(F, e);
    }
    break;
  case LENDLE_N_MEMBER:
  case LENDLE_N_INDEX:
    if (n->kind == LENDLE_N_INDEX)
      repoint_check(F, e);
    if (place_of(F, S, e) < 0) {
      temp_used_up(F, n->a, n->loc);
      v = temp_storage(F, e);
      if (n->kind == LENDLE_N_MEMBER && n->op == 0)
        temp_struct_field(F, e, &v);
    }
    break;
  case LENDLE_N_BINARY:
    if (n->op == LENDLE_B_ASSIGN || n->op == LENDLE_B_COMPOUND)
      repoint_check(F, e);
    if (n->op == LENDLE_B_ASSIGN) {
      v = assign(F, S, e);
    } else if (n->op == LENDLE_B_COMPOUND) {
      int32_t p = place_of(F, S, n->a);
      if (p >= 0) {
        own_arith(F, p, n->loc);
        own_use(F, S, p, n->loc, false, false);
        if (through_ref(F, p, p_depth(F, p)))
          err(F, n->loc, LENDLE_D_AssignThroughRef, 1, place_name(F, p), NULL);
        access(F, S, p, A_READ, n->loc, -1);
        access(F, S, p, A_WRITE, n->loc, -1);
        via_changed(F, S, p); // (p++, p += n: re-pointed)
        if (p_depth(F, p) == 0) {
          vm_erase(&S->status, p_root(F, p));
          vm_erase(&S->okv, p_root(F, p));
        }
      }
      v.k = V_SCALAR;
    } else if (n->op == LENDLE_B_COMMA) {
      v = val(F, n->b);
    } else if (n->op == LENDLE_B_ADDITIVE && (n->flags & LENDLE_F_PTR)) {
      repoint_check(F, e);
      v = val(F, (ir_node(nodes, n->a)->flags & LENDLE_F_PTR) ? n->a : n->b);
      v.derived = true;
    } else {
      if (n->op == LENDLE_B_EQ || n->op == LENDLE_B_NE) {
        temp_used_up(F, n->a, n->loc);
        temp_used_up(F, n->b, n->loc);
      }
      v.k = V_SCALAR;
      // `failed = f(..) != 0`: the flag carries f's status (find_status_vars)
      if (u8s_get(&F->flag_node, e))
        v.status = val(F, (ir_node(nodes, n->a)->flags & LENDLE_F_ICONST) ? n->b : n->a).status;
    }
    break;
  case LENDLE_N_FULL:
    v = val(F, n->a); // ({ ...; x; }): x's value
    break;
  case LENDLE_N_COND: {
    struct LT(absval, r) a = val(F, n->a);
    struct LT(absval, r) b = val(F, n->b);
    v = a.k == V_NULL ? b : a;
    v.has_place = false;
    // fresh or zeroed only if both arms are (NULL is either)
    v.fresh = (a.fresh || a.k == V_NULL) && (b.fresh || b.k == V_NULL);
    v.zeroed = (a.zeroed || a.k == V_NULL) && (b.zeroed || b.k == V_NULL);
    v.outer = iset_union(A, v.outer, b.outer);
    v.inner = iset_union(A, v.inner, b.inner);
    v.marks = iset_union(A, v.marks, b.marks);
    // `c ? f(&b) : g(&b)` with the same test: the join merged the two
    // call sites' effects as the first one's (see join_into)
    v.status = NULL;
    if (iset_size(a.status) == 1 && iset_size(b.status) == 1 && iset_get(a.status, 0) > 0 &&
        iset_get(b.status, 0) > 0 && same_pred(F, iset_get(a.status, 0), iset_get(b.status, 0)))
      v.status =
          iset_one(F->A, iset_get(a.status, 0) < iset_get(b.status, 0) ? iset_get(a.status, 0)
                                                                       : iset_get(b.status, 0));
    // `rc ? 1 : 0` (constants that fail and succeed as rc does): rc's
    // status as the test read it (the joins since kept its effects
    // pending; see join_into)
    int64_t ka = 0, kb = 0;
    if (n->field >= 0 && const_of(F, n->a, &ka) && const_of(F, n->b, &kb)) {
      const struct iset *ts = val(F, n->field).status;
      if (iset_size(ts) == 1 && iset_get(ts, 0) > 0) {
        int32_t site = iset_get(ts, 0);
        const struct LT(sig, r) *cs = site_sig(F, site);
        struct rset P = rel_set(cs->ok_rel, cs->ok_k);
        uint8_t ot = outcome(rel_set(LENDLE_REL_NE, 0), P),
                of = outcome(rel_set(LENDLE_REL_EQ, 0), P);
        if (ot && of && site_outcome(F, site, ka) == ot && site_outcome(F, site, kb) == of)
          v.status = ts;
      }
    }
    v.okc = a.okc == b.okc ? a.okc : OUT_UNKNOWN;
    v.own_temp = a.own_temp || b.own_temp;
    if (a.k == V_NULL && b.k == V_NULL)
      v.k = V_NULL;
    // Whatever the value flows into gets either arm: both are moved or
    // borrowed (Rust: a conditional move of either).
    v.arm_a = n->a;
    v.arm_b = n->b;
    break;
  }
  case LENDLE_N_CALL:
    v = call_held(F, S, e);
    // alloca(n): a borrow of this function's frame, like a local array
    if (n->var >= 0) {
      v = av_unknown();
      v.k = V_BORROW;
      v.has_addr = true;
      v.addr = n->var;
      v.inner_owner = n->var;
      break;
    }
    // a pointer a call returned, not a fresh owner: what it points to has
    // no place
    if (!v.own_temp && (v.k == V_BORROW || v.k == V_RAW))
      v.untracked = UT_CALL;
    break;
  case LENDLE_N_STRING:
    v.k = V_BORROW;
    v.ann.is_ptr = true;
    v.ann.kind = LENDLE_PK_REF;
    v.ann.lt = F->T->s_static;
    break;
  case LENDLE_N_INITLIST:
    for (uint32_t i = 0; i < n->list.n; i++) {
      struct LT(absval, r) x = val(F, ir_id(n->list, i));
      v.inner = iset_union(A, v.inner, x.outer);
      v.inner = iset_union(A, v.inner, x.inner);
    }
    v.k = V_SCALAR;
    break;
  case LENDLE_N_COMPLIT:
    if (n->var >= 0)
      complit(F, S, e);
    v = val(F, n->a);
    break;
  case LENDLE_N_SCALAR:
    v.k = V_SCALAR;
    break;
  default:
    if ((n->flags2 & LENDLE_F2_ATOMIC) && n->a >= 0) {
      // __atomic_*(&p, ...) on a pointer: no contract (fail closed, h76).
      // What it reaches is unknown afterwards, so nothing follows on.
      struct LT(absval, r) pv = val(F, n->a);
      int32_t q = pv.has_addr ? pv.addr
                  : pv.has_place && pv.ann.is_ptr && !pv.derived ? p_deref(F, pv.place) : -1;
      err(F, n->loc, LENDLE_D_UntrackedAtomic, 1, q >= 0 ? place_name(F, q) : "its argument", NULL);
      if (q >= 0) {
        erase_sub(F, S, q);
        set_own(F, S, q, UNKNOWN, n->loc);
        alias_forget_at(F, S, q);
        if (p_depth(F, q) == 0) {
          vm_erase(&S->alias, q);
          via_changed(F, S, q);
        }
      }
    }
    if (n->flags2 & LENDLE_F2_VAARG) {
      // va_arg(ap, T *): a borrow for this call only; a struct by value:
      // its borrows are, and its owners are this function's (h75)
      struct ann ta = type_ann(F, n->type);
      if (ta.is_ptr && !ta.fn_ptr && !ann_own(&ta)) {
        // (its kind stays unknown: va_arg into an owner is untracked, h67)
        v.outer = iset_one(A, mk_va_loan(F, e));
      } else if (!ta.is_ptr && ta.rec >= 0) {
        v.k = V_SCALAR;
        v.own_struct = struct_owns(F, &ta);
        v.inner = iset_one(A, mk_va_loan(F, e));
      }
    }
    break;
  }
  if ((n->flags & LENDLE_F_NPC) && !(n->flags & LENDLE_F_INT))
    v.k = V_NULL;
  // CURLE_OK, -1, NULL: as this function's result, a success or not
  if (n->flags & LENDLE_F_ICONST) {
    v.okc = self_outcome(F, LENDLE_REL_EQ, n->ival);
    if (n->ival >= 0 && n->ival < KONST_MAX)
      v.status = iset_one(F->A, konst(n->ival));
  } else if (v.k == V_NULL)
    v.okc = self_outcome(F, LENDLE_REL_EQ, 0);
  if (F->rawn.n && u8s_get(&F->rawn, e) && !v.rawp && v.k != V_NULL) {
    v.rawp = true;
    v.outer = v.inner = NULL;
  }
  *absvals_at(&F->vals, e) = v;
  *u8s_at(&F->has_val, e) = 1;
}

lifetimes(r) static void access_dead(struct LT(fa, r) *F,
                                     const struct LT(state, r) *S, int32_t p, lendle_loc loc) {
  if (!F->reporting)
    return;
  uint32_t n = in_scope(F, S);
  for (uint32_t i = 0; i < n; i++) {
    struct loan L = loans_get(&F->loans, ivec_get(&F->scope_loan, i));
    int32_t holder = ivec_get(&F->scope_var, i);
    if (L.param >= 0 || L.region >= 0 || L.place < 0)
      continue;
    if (!overlap(F, L.place, p) || p_has_deref(F, L.place))
      continue;
    if (holder == p_root(F, p))
      continue;
    if (err(F, loc, LENDLE_D_NotLongEnough, 1, place_name(F, p), NULL)) {
      note(F, L.loc, LENDLE_N_BorrowHere, 1, place_name(F, L.place));
      lendle_loc u = later_use(F, holder);
      if (u)
        note(F, u, LENDLE_N_UsedLater, 0, NULL);
    }
    return;
  }
}

// Scope end of variable v.
lifetimes(r) static void lifetime_ends(struct LT(fa, r) *F, struct LT(state, r) *S,
                                       int32_t v, lendle_loc loc, bool triggered) {
  struct lendle_vars vars = F->vars;
  via_forget(F, S, v);
  bool saved = F->reporting;
  // (declared in unsafe code and ending there; a variable an unsafe
  // statement declares lives on in checked code: `unsafe T *own o = r;`)
  if (F->reporting && diag_unchecked(F->D, ir_var(vars, v)->loc) &&
      (!loc || diag_unchecked(F->D, loc)))
    F->reporting = false;
  struct ann a = var_ann(F, v);
  if (ann_own(&a) && !a.is_array) {
    struct owninfo o = lookup_own(F, S, v);
    if (o.bits & INIT) {
      bool maybe = o.bits & (MOVED | FREED); // null on other paths: still a leak
      if (err(F, loc, maybe ? LENDLE_D_LeakMaybe : LENDLE_D_Leak, 1, var_name(F, v), NULL))
        note(F, ir_var(vars, v)->loc, LENDLE_N_DeclaredHere, 1, var_name(F, v));
    }
  }
  // owned fields of a local struct value (each of them: b11)
  bool noted = false;
  for (uint32_t i = 0; i < S->owned.n; i++) {
    int32_t op = ord_place(F, ownvec_ref(&S->owned, i)->ord);
    if (p_root(F, op) != v || p_depth(F, op) == 0 || p_has_deref(F, op))
      continue;
    uint8_t ob = ownvec_ref(&S->owned, i)->bits;
    if ((places_ref(&F->places, op)->loose ? none_released(ob, INIT) : (ob & INIT)) &&
        err(F, loc, LENDLE_D_Leak, 1, place_name(F, op), NULL) && !noted) {
      note(F, ir_var(vars, v)->loc, LENDLE_N_DeclaredHere, 1, var_name(F, v));
      noted = true;
    }
  }
  check_moved_through(F, S, v, loc);
  if (triggered)
    access_dead(F, S, v, loc); // storage ends: loans on v itself must be dead
  F->reporting = saved;
  vm_erase(&S->outer, v);
  vm_erase(&S->inner, v);
  vm_erase(&S->marks, v);
  vm_erase(&S->alias, v);
  via_changed(F, S, v);
  vm_erase(&S->same, v);
  vm_erase(&S->status, v);
  vm_erase(&S->okv, v);
  mem_forget(S, v);
  erase_sub(F, S, v);
  bool found;
  uint32_t i = own_find(&S->owned, place_ord(F, v), &found);
  if (found)
    own_erase_at(&S->owned, i);
}

lifetimes(r) static void transfer(struct LT(fa, r) *F, struct LT(state, r) *S,
                                  const struct lendle_elem *el) {
  double t0 = F->T->profile ? prof_now() : 0;
  if (el->kind == LENDLE_E_END) {
    lifetime_ends(F, S, el->var, el->loc, el->triggered);
  } else {
    bool saved = F->reporting;
    if (F->reporting && diag_unchecked(F->D, el->loc))
      F->reporting = false;
    stmt(F, S, el->node);
    F->reporting = saved;
  }
  if (F->T->profile)
    prof_add(P_TRANSFER, prof_now() - t0);
}

// ---------------------------------------------------------------------------
// Function exit, branch refinement, the driver

lifetimes(r) static void apply_site(struct LT(fa, r) *F, struct LT(state, r) *S, int32_t site,
                                    uint8_t out);

// What parameter P (annotation a, contract ef) must have done by a return
// on outcome `side` (OK_SIDE, ERR_SIDE; `word` says it, for a function with
// status-correlated effects): the body's half of struct effect, read from
// the same table as the calls' half. Whether it reported something.
lifetimes(r) static bool check_post(struct LT(fa, r) *F, const struct LT(state, r) *S, int32_t p,
                                    const struct ann *a, const struct effect *ef, int side,
                                    lendle_loc loc, const char *word) {
  struct lendle_vars vars = F->vars;
  bool hit = false;
  uint8_t self = eff_self(ef, side), post = eff_post(ef, side);
  if (self == POST_TAKEN) {
    // an owned parameter is consumed
    struct owninfo o = lookup_own(F, S, p);
    if (o.bits & INIT)
      if ((hit = err(F, loc, LENDLE_D_LeakParam, 1, var_name(F, p), NULL)))
        note(F, ir_var(vars, p)->loc, LENDLE_N_DeclaredHere, 1, var_name(F, p));
    return hit;
  }
  if (self == POST_UNTOUCHED) {
    // ...or, on the outcome it isn't taken, still the caller's, whole
    struct owninfo o = lookup_own(F, S, p);
    if ((o.bits & (MOVED | FREED)) &&
        (hit = err(F, loc, LENDLE_D_StatusKept, 2, var_name(F, p), word)) && o.where)
      note(F, o.where, (o.bits & FREED) ? LENDLE_N_FreedHere : LENDLE_N_MovedHere, 0, NULL);
    if (!hit && a->rec >= 0 && rec_has_own(F, a->rec, 0)) {
      int32_t g = field_with(F, S, p_deref(F, p), a->rec, MOVED | FREED, 0);
      if (g >= 0) {
        struct owninfo og = lookup_own(F, S, g);
        if ((hit = err(F, loc, LENDLE_D_MovedOutOfBorrow, 1, place_name(F, g), NULL)) && og.where)
          note(F, og.where, (og.bits & FREED) ? LENDLE_N_FreedHere : LENDLE_N_MovedHere, 0, NULL);
      }
    }
    return hit;
  }
  if (!a->is_ptr)
    return hit;
  int32_t d = p_deref(F, p);
  bool fields = a->rec >= 0 && rec_has_own(F, a->rec, 0);
  switch (post) {
  case POST_FILLED:
    // every owned field it reaches is set before returning
    if (ef->pre == PRE_EMPTY && fields) {
      int32_t f = field_with(F, S, d, a->rec, UNINIT, 0);
      if (f >= 0 &&
          (hit = err(F, loc, LENDLE_D_UninitAtReturn, 2, place_name(F, f), var_name(F, p))))
        note(F, ir_var(vars, p)->loc, LENDLE_N_DeclaredHere, 1, var_name(F, p));
    }
    // *out is set (or null) before returning
    if (ef->pre == PRE_EMPTY && ef->out && (lookup_own(F, S, d).bits & UNINIT))
      if ((hit = err(F, loc, LENDLE_D_UninitAtReturn, 2, place_name(F, d), var_name(F, p))))
        note(F, ir_var(vars, p)->loc, LENDLE_N_DeclaredHere, 1, var_name(F, p));
    break;
  case POST_RELEASED:
    // every owned field it reaches is freed, moved out or null
    if (fields) {
      int32_t f = field_with(F, S, d, a->rec, INIT, 0);
      if (f >= 0 &&
          (hit = err(F, loc, LENDLE_D_DropAtReturn, 2, place_name(F, f), var_name(F, p))))
        note(F, ir_var(vars, p)->loc, LENDLE_N_DeclaredHere, 1, var_name(F, p));
    }
    break;
  case POST_NULLED: {
    // every owned field it reaches is null (freed and reset, or never
    // set); T *own *clear p: *p is
    int32_t f = -1, g = -1;
    if (a->inner_kind == LENDLE_PK_OWN) {
      uint8_t bits = lookup_own(F, S, d).bits;
      f = (bits & (INIT | UNKNOWN)) ? d : -1;
      g = (bits & (MOVED | FREED | UNINIT)) ? d : -1;
    } else if (fields) {
      f = field_with(F, S, d, a->rec, INIT | UNKNOWN, 0);
      g = field_with(F, S, d, a->rec, MOVED | FREED | UNINIT, 0);
    }
    if (f >= 0) {
      if ((hit = err(F, loc, LENDLE_D_ClearAtReturn, 2, place_name(F, f), var_name(F, p))))
        note(F, ir_var(vars, p)->loc, LENDLE_N_DeclaredHere, 1, var_name(F, p));
    } else if (g >= 0) {
      struct owninfo o = lookup_own(F, S, g);
      if ((hit = err(F, loc, LENDLE_D_ClearNotNull, 2, place_name(F, g), var_name(F, p))) &&
          o.where)
        note(F, o.where, (o.bits & FREED) ? LENDLE_N_FreedHere : LENDLE_N_MovedHere, 0, NULL);
    }
    break;
  }
  case POST_UNTOUCHED: {
    // the effect skipped: an out-parameter or init function leaves nothing
    // owned (untouched, or null); a drop or clear parameter is left valid,
    // as any mutable borrow
    int32_t f = -1;
    if (ef->pre == PRE_EMPTY && ef->out) {
      if (lookup_own(F, S, d).bits & (INIT | MOVED | FREED | UNKNOWN))
        f = d;
    } else if (ef->pre == PRE_EMPTY && fields) {
      f = field_with(F, S, d, a->rec, INIT | MOVED | FREED | UNKNOWN, 0);
    } else if (fields) {
      int32_t g = field_with(F, S, d, a->rec, MOVED | FREED, 0);
      if (g >= 0) {
        struct owninfo o = lookup_own(F, S, g);
        if ((hit = err(F, loc, LENDLE_D_MovedOutOfBorrow, 1, place_name(F, g), NULL)) && o.where)
          note(F, o.where, (o.bits & FREED) ? LENDLE_N_FreedHere : LENDLE_N_MovedHere, 0, NULL);
      }
      return hit;
    }
    if (f >= 0)
      hit = err(F, loc, borrow_out_only(F, p) ? LENDLE_D_StatusOutSet : LENDLE_D_StatusNotTaken,
                2, place_name(F, f), word);
    break;
  }
  default:
    break;
  }
  return hit;
}

lifetimes(r) static void exit_checks(struct LT(fa, r) *F, struct LT(state, r) *S,
                                     int32_t b) {
  const struct lendle_fn *fn = F->fn;
  struct lendle_nodes nodes = F->nodes;
  struct lendle_vars vars = F->vars;
  const struct lendle_block *bb = ir_block(fn->blocks, b);
  lendle_loc loc = 0;
  for (uint32_t i = bb->elems.n; i-- > 0;)
    if (ir_elem(bb->elems, i)->kind == LENDLE_E_STMT &&
        ir_node(nodes, ir_elem(bb->elems, i)->node)->kind == LENDLE_N_RETURN) {
      loc = ir_elem(bb->elems, i)->loc;
      break;
    }
  if (!loc)
    loc = fn->rbrace;
  bool saved = F->reporting;
  if (F->reporting && diag_unchecked(F->D, loc))
    F->reporting = false;
  // A function with status-correlated effects: what this return is. A
  // constant or a tested status is one outcome; the status of a call with
  // the same idea of success is both, each with that call's effects as
  // they are then; anything else may be either, so both outcomes'
  // requirements apply.
  const struct LT(state, r) *Sok = S;
  const struct LT(state, r) *Serr = S;
  struct LT(state, r) sok, serr;
  memset(&sok, 0, sizeof sok);
  memset(&serr, 0, sizeof serr);
  bool either = false;
  if (F->self->status) {
    int32_t ro = i32s_get(&F->ret_out, b);
    if (ro == OUT_OK) {
      Serr = NULL;
    } else if (ro == OUT_ERR) {
      Sok = NULL;
    } else if (ro < 0) {
      state_copy(F->A, &sok, S);
      apply_site(F, &sok, -ro, OUT_OK);
      state_copy(F->A, &serr, S);
      apply_site(F, &serr, -ro, OUT_ERR);
      Sok = &sok;
      Serr = &serr;
    } else {
      either = true;
    }
  }
  for (uint32_t i = 0; i < fn->params.n && i < F->self->np; i++) {
    int32_t p = ir_id(fn->params, i);
    if (u8s_get(&F->repointed, p))
      continue; // (an error where it is pointed elsewhere)
    struct ann a = var_ann(F, p);
    // a struct passed by value goes away here, and the borrows it holds
    // with it, as a local's at its scope end (h72)
    if (!a.is_ptr && !a.is_array && a.rec >= 0)
      check_moved_through(F, S, p, loc);
    const struct effect *ef = effects_ref(&F->self->eff, i);
    if (a.when == LENDLE_WHEN_ALWAYS || !F->self->status) {
      check_post(F, S, p, &a, ef, OK_SIDE, loc, NULL);
      continue;
    }
    // the outcome where the effect happens first
    int first = a.when == LENDLE_WHEN_OK ? OK_SIDE : ERR_SIDE;
    bool hit = false;
    for (int k = 0; k < 2; k++) {
      int side = k == 0 ? first : 1 - first;
      const struct LT(state, r) *Ss = side == OK_SIDE ? Sok : Serr;
      if (Ss)
        hit = check_post(F, Ss, p, &a, ef, side, loc, side == OK_SIDE ? "succeeds" : "fails") ||
              hit;
    }
    if (hit && either)
      note(F, loc, LENDLE_N_Info, 1,
           "this return may succeed or fail: return a constant, or test the status first");
  }
  for (uint32_t i = 0; i < S->owned.n; i++) {
    struct ownent o = ownvec_get(&S->owned, i);
    int32_t op = ord_place(F, o.ord);
    int32_t root = p_root(F, op);
    // owned fields of a struct parameter passed by value
    if (is_param(F, root) && p_depth(F, op) > 0 && !p_has_deref(F, op) &&
        (places_ref(&F->places, op)->loose ? none_released(o.bits, INIT) : (o.bits & INIT))) {
      if (err(F, loc, LENDLE_D_LeakParam, 1, place_name(F, op), NULL))
        note(F, ir_var(vars, root)->loc, LENDLE_N_DeclaredHere, 1, var_name(F, root));
      continue;
    }
    if (!is_param(F, root) || p_depth(F, op) == 0 || !(o.bits & (MOVED | FREED)))
      continue;
    if (!is_borrow_var(F, root))
      continue;
    // a drop parameter's owned fields are meant to be gone, and a clear
    // parameter's are checked above (both, when their effect depends on
    // the status, on the returns where it doesn't happen too)
    struct ann ra = var_ann(F, root);
    if ((ra.is_drop || ra.is_clear) && p_depth(F, op) >= 2 && fields_only(F, op, 1))
      continue;
    if (ra.is_clear && ra.inner_kind == LENDLE_PK_OWN && p_depth(F, op) == 1)
      continue; // T *own *clear pp: *pp is checked above too
    if (err(F, loc, LENDLE_D_MovedOutOfBorrow, 1, place_name(F, op), NULL))
      note(F, o.where, (o.bits & FREED) ? LENDLE_N_FreedHere : LENDLE_N_MovedHere, 0, NULL);
  }
  if (S->regions.n)
    if (err(F, (lendle_loc)ivec_get(&F->region_locs, ivec_get(&S->regions, S->regions.n - 1)),
            LENDLE_D_RegionOpenAtReturn, 0, NULL, NULL))
      note(F, loc, LENDLE_N_Info, 1, "function returns here");
  F->reporting = saved;
}

// What a null test tells about owned place P.
lifetimes(r) static void refine_own(struct LT(fa, r) *F, struct LT(state, r) *S, int32_t p,
                                    bool isNull) {
  if (loose_at(F, S, p))
    return; // (a test of one element says nothing of the others)
  struct owninfo o = lookup_own(F, S, p);
  if (isNull) {
    if (o.bits & (INIT | UNKNOWN | NUL)) {
      erase_sub(F, S, p);
      set_own(F, S, p, NUL, o.where);
      // a null owner points to no memory: no fields left to set (f28:
      // `if (n) { n->next = NULL; ... } return n;`)
      if (p_depth(F, p) == 0)
        mem_forget(S, p);
    }
  } else {
    uint8_t nb = o.bits & (uint8_t)~NUL;
    if (!nb)
      nb = INIT;
    set_own(F, S, p, nb, o.where);
  }
}

// Null refinement on the edge to successor number `succ`.
lifetimes(r) static void refine_null(struct LT(fa, r) *F, struct LT(state, r) *S,
                                     int32_t b, uint32_t succ) {
  const struct lendle_block *bb = ir_block(F->blocks, b);
  if (bb->succs.n != 2 || bb->null_node < 0)
    return;
  int32_t p = place_of(F, S, bb->null_node);
  if (p < 0)
    return;
  bool isNull = (succ == 0) == bb->null_when_true;
  struct ann a = place_ann(F, p);
  if (ann_own(&a)) {
    refine_own(F, S, p, isNull);
    // n = l->head; if (!n): l->head held NULL, so nothing was moved out
    const struct iset *t = p_depth(F, p) == 0 ? vm_get(&S->same, p) : NULL;
    // (an element of many: as a store into it, see set_own1)
    if (isNull && iset_size(t) == 1 && (lookup_own(F, S, iset_get(t, 0)).bits & MOVED)) {
      erase_sub(F, S, iset_get(t, 0));
      set_own(F, S, iset_get(t, 0), NUL, 0);
    }
  } else if (ann_borrow(&a) && p_depth(F, p) == 0) {
    // a borrow holding an owned pointer's value (cur = p; if (!cur) ...)
    const struct iset *t = vm_get(&S->same, p);
    if (iset_size(t) == 1)
      refine_own(F, S, iset_get(t, 0), isNull);
    if (isNull)
      lset(F, &S->outer, p_root(F, p), NULL);
    // a null T *own *uninit out has no *out to set (Rust: None)
    if (isNull && a.is_uninit && is_param(F, p) &&
        (a.inner_kind == LENDLE_PK_OWN || borrow_out_only(F, p))) {
      erase_sub(F, S, p_deref(F, p));
      set_own(F, S, p_deref(F, p), NUL, 0);
    }
  }
}

static uint8_t neg_rel(uint8_t r) {
  switch (r) {
  case LENDLE_REL_EQ: return LENDLE_REL_NE;
  case LENDLE_REL_NE: return LENDLE_REL_EQ;
  case LENDLE_REL_LT: return LENDLE_REL_GE;
  case LENDLE_REL_LE: return LENDLE_REL_GT;
  case LENDLE_REL_GT: return LENDLE_REL_LE;
  case LENDLE_REL_GE: return LENDLE_REL_LT;
  default: return LENDLE_REL_NONE;
  }
}

// What taking successor `succ` of block BB says about its tested value,
// as a status that succeeds when `x prel pk`.
static uint8_t edge_outcome(const struct lendle_block *bb, uint32_t succ, uint8_t prel,
                            int64_t pk) {
  struct rset P = rel_set(prel, pk);
  if (bb->case_kind.n) {
    uint8_t kind = ir_byte(bb->case_kind, succ);
    if (kind == 1)
      return outcome(rel_set(LENDLE_REL_EQ, ir_i64(bb->case_k, succ)), P);
    if (kind != 2 || (prel != LENDLE_REL_EQ && prel != LENDLE_REL_NE))
      return OUT_UNKNOWN;
    // default: none of the cases, so not pk if that is one of them
    for (uint32_t j = 0; j < bb->succs.n; j++)
      if (ir_byte(bb->case_kind, j) == 1 && ir_i64(bb->case_k, j) == pk)
        return prel == LENDLE_REL_EQ ? OUT_ERR : OUT_OK;
    return OUT_UNKNOWN;
  }
  if (bb->succs.n != 2 || bb->cond_rel == LENDLE_REL_NONE)
    return OUT_UNKNOWN;
  uint8_t rel = succ == 0 ? bb->cond_rel : neg_rel(bb->cond_rel);
  return status_outcome(rel_set(rel, bb->cond_k), prel, pk);
}

// Whether the edge to successor SUCC of block BB can be taken when its
// tested value is K.
static bool konst_edge(const struct lendle_block *bb, uint32_t succ, int64_t k) {
  if (bb->case_kind.n) {
    uint8_t kind = ir_byte(bb->case_kind, succ);
    if (kind == 1)
      return ir_i64(bb->case_k, succ) == k;
    if (kind != 2)
      return true;
    for (uint32_t j = 0; j < bb->succs.n; j++)
      if (ir_byte(bb->case_kind, j) == 1 && ir_i64(bb->case_k, j) == k)
        return false;
    return true;
  }
  if (bb->succs.n != 2 || bb->cond_rel == LENDLE_REL_NONE)
    return true;
  uint8_t rel = succ == 0 ? bb->cond_rel : neg_rel(bb->cond_rel);
  return outcome(rel_set(LENDLE_REL_EQ, k), rel_set(rel, bb->cond_k)) != OUT_ERR;
}

// Node E (through casts and ?:) is a call with status-correlated effects.
lifetimes(r) static bool status_call(const struct LT(fa, r) *F, int32_t e) {
  while (e >= 0 && (ir_node(F->nodes, e)->kind == LENDLE_N_ICAST ||
                    ir_node(F->nodes, e)->kind == LENDLE_N_FULL))
    e = ir_node(F->nodes, e)->a;
  if (e < 0)
    return false;
  const struct lendle_node *n = ir_node(F->nodes, e);
  if (n->kind == LENDLE_N_COND)
    return status_call(F, n->a) || status_call(F, n->b);
  return n->kind == LENDLE_N_CALL && n->sig >= 0 && sigs_ref(F->sigs, n->sig)->status;
}

#define FLAG_MIXED 255

// `f(..) != K` (or ==, either way round, through casts) with f a call with
// status-correlated effects: the comparison node, else -1. *rel and *k say
// what a true value means for the status.
lifetimes(r) static int32_t flag_test(const struct LT(fa, r) *F, int32_t e, uint8_t *rel,
                                      int64_t *k) {
  while (e >= 0 && (ir_node(F->nodes, e)->kind == LENDLE_N_ICAST ||
                    ir_node(F->nodes, e)->kind == LENDLE_N_FULL))
    e = ir_node(F->nodes, e)->a;
  if (e < 0)
    return -1;
  const struct lendle_node *n = ir_node(F->nodes, e);
  if (n->kind != LENDLE_N_BINARY || (n->op != LENDLE_B_EQ && n->op != LENDLE_B_NE) ||
      n->a < 0 || n->b < 0)
    return -1;
  int32_t c = n->a, kn = n->b;
  if (!(ir_node(F->nodes, kn)->flags & LENDLE_F_ICONST)) {
    c = n->b;
    kn = n->a;
  }
  if (!(ir_node(F->nodes, kn)->flags & LENDLE_F_ICONST) || !status_call(F, c))
    return -1;
  *rel = n->op == LENDLE_B_EQ ? LENDLE_REL_EQ : LENDLE_REL_NE;
  *k = ir_node(F->nodes, kn)->ival;
  return e;
}

// Variable V is assigned (or initialized with) node X. In the first pass
// (mark false) what it holds is noted: a flag's test, a plain status
// (FLAG_PLAIN), or both or two tests (FLAG_MIXED); in the second, the
// comparisons stored into a flag variable are marked.
#define FLAG_PLAIN 254
lifetimes(r) static void status_var_store(struct LT(fa, r) *F, int32_t v, int32_t x, bool mark) {
  uint8_t rel = 0;
  int64_t k = 0;
  int32_t t = flag_test(F, x, &rel, &k);
  if (mark) {
    if (t >= 0 && u8s_get(&F->flag_rel, v) != FLAG_MIXED)
      *u8s_at(&F->flag_node, t) = 1;
    return;
  }
  if (t < 0 && !status_call(F, x))
    return;
  *u8s_at(&F->stvar, v) = 1;
  uint8_t now = t >= 0 ? rel : FLAG_PLAIN;
  if (u8s_get(&F->flag_rel, v) == 0) {
    *u8s_at(&F->flag_rel, v) = now;
    *i64s_at(&F->flag_k, v) = k;
  } else if (u8s_get(&F->flag_rel, v) != now || i64s_get(&F->flag_k, v) != k) {
    *u8s_at(&F->flag_rel, v) = FLAG_MIXED;
  }
}

// What parameter variable V must leave in what it points to at each
// return ("uninit", "drop", "clear"), or NULL: a contract about the
// caller's object.
lifetimes(r) static const char *ref(static)
    repoint_obligation(const struct LT(fa, r) * F, int32_t v) {
  if (v < 0 || !is_param(F, v))
    return NULL;
  int32_t i = ir_var(F->vars, v)->param;
  if (i < 0 || (uint32_t)i >= F->self->np)
    return NULL;
  const struct effect *ef = effects_ref(&F->self->eff, i);
  for (int k = 0; k < 2; k++) {
    if (ef->post[k] == POST_RELEASED)
      return "drop";
    if (ef->post[k] == POST_NULLED)
      return "clear";
    if (ef->post[k] == POST_FILLED)
      return "uninit";
  }
  return NULL;
}

lifetimes(r) static int32_t value_place(struct LT(fa, r) *F, int32_t e);

// Node E reaches past the first element a parameter variable points to
// (p[i] with i not the constant 0, p + i): that variable, else -1. Its
// contract is about one object, and what it reaches is many (p[1] is
// *(p + 1): it adds to p).
lifetimes(r) static int32_t elem_param(struct LT(fa, r) *F, int32_t e) {
  const struct lendle_node *n = ir_node(F->nodes, e);
  int32_t v = -1;
  if (n->kind == LENDLE_N_INDEX && (n->flags2 & LENDLE_F2_INDEXED))
    v = value_place(F, n->a);
  else if (n->kind == LENDLE_N_BINARY && n->op == LENDLE_B_ADDITIVE && (n->flags & LENDLE_F_PTR))
    v = value_place(F, e);
  return v >= 0 && v < (int32_t)F->fn->vars.n && is_param(F, v) ? v : -1;
}

// The parameters with an exit obligation that the body assigns, steps
// (p++) or adds to (p + i, p[i]).
lifetimes(r) static void find_repointed(struct LT(fa, r) *F) {
  for (uint32_t e = 0; e < F->fn->nodes.n; e++) {
    const struct lendle_node *n = ir_node(F->nodes, e);
    bool w =
        (n->kind == LENDLE_N_BINARY && (n->op == LENDLE_B_ASSIGN || n->op == LENDLE_B_COMPOUND)) ||
        (n->kind == LENDLE_N_UNARY && n->op == LENDLE_U_INCDEC);
    int32_t v = -1;
    if (w && n->a >= 0 && ir_node(F->nodes, n->a)->kind == LENDLE_N_VAR)
      v = ir_node(F->nodes, n->a)->var;
    else
      v = elem_param(F, (int32_t)e);
    if (v >= 0 && repoint_obligation(F, v))
      *u8s_at(&F->repointed, v) = 1;
  }
}

// The pointer place whose value expression E is (through casts, `,`,
// arithmetic, `p++` and `p = q`), or -1.
lifetimes(r) static int32_t value_place(struct LT(fa, r) *F, int32_t e) {
  struct lendle_nodes nodes = F->nodes;
  for (int d = 0; e >= 0 && d < 32; d++) {
    const struct lendle_node *n = ir_node(nodes, e);
    if (n->kind == LENDLE_N_ICAST || n->kind == LENDLE_N_ECAST) {
      if (n->op == LENDLE_C_LTOR)
        return place_of(F, NULL, n->a);
      if (n->op != LENDLE_C_NOOP && n->op != LENDLE_C_BITCAST)
        return -1;
      e = n->a;
    } else if (n->kind == LENDLE_N_FULL) {
      e = n->a;
    } else if (n->kind == LENDLE_N_BINARY && n->op == LENDLE_B_COMMA) {
      e = n->b;
    } else if (n->kind == LENDLE_N_BINARY && n->op == LENDLE_B_ADDITIVE &&
               (n->flags & LENDLE_F_PTR)) {
      e = (ir_node(nodes, n->a)->flags & LENDLE_F_PTR) ? n->a : n->b;
    } else if ((n->kind == LENDLE_N_UNARY && n->op == LENDLE_U_INCDEC) ||
               (n->kind == LENDLE_N_BINARY && n->op == LENDLE_B_ASSIGN)) {
      return place_of(F, NULL, n->a);
    } else if (n->kind == LENDLE_N_CALL && n->sig >= 0 &&
               sigs_ref(F->sigs, n->sig)->builtin == B_REALLOC &&
               sigs_ref(F->sigs, n->sig)->take >= 0 &&
               (uint32_t)sigs_ref(F->sigs, n->sig)->take < n->list.n / 2) {
      e = ir_id(n->list, 2 * sigs_ref(F->sigs, n->sig)->take); // realloc(p, n): the same array
    } else {
      return -1;
    }
  }
  return -1;
}

// The pointers this function uses as arrays (struct place, arr): indexed
// with anything but the constant 0, stepped, offset or compounded, and,
// as what they point to is the same, those copied to or from one
// (`p = v->items; p[i]`, `t = realloc(v->items, n); v->items = t`).
// What they point to is one summary place for every element (elem_flags).
lifetimes(r) static void find_array_ptrs(struct LT(fa, r) *F) {
  struct lendle_nodes nodes = F->nodes;
  struct lendle_types types = F->tu->types;
  struct LT(ivec, r) marks = {NULL, 0, 0}, edges = {NULL, 0, 0};
  // container_of, `(struct item *)((char *)p - offsetof(struct item, link))`:
  // a byte offset of another type cast to a struct pointer names one
  // object, not an element (k12)
  struct LT(bools, r) one = {NULL, 0};
  for (uint32_t e = 0; e < F->fn->nodes.n; e++) {
    const struct lendle_node *n = ir_node(nodes, e);
    if (n->kind != LENDLE_N_ECAST || n->type < 0 || !ir_type(types, n->type)->is_ptr ||
        ir_type(types, n->type)->rec < 0 || n->a < 0)
      continue;
    int32_t a = n->a;
    while (a >= 0 &&
           (ir_node(nodes, a)->kind == LENDLE_N_FULL ||
            (ir_node(nodes, a)->kind == LENDLE_N_ICAST && ir_node(nodes, a)->op == LENDLE_C_NOOP)))
      a = ir_node(nodes, a)->a;
    if (a < 0 || ir_node(nodes, a)->kind != LENDLE_N_BINARY ||
        ir_node(nodes, a)->op != LENDLE_B_ADDITIVE || !(ir_node(nodes, a)->flags & LENDLE_F_PTR) ||
        ir_node(nodes, a)->type < 0)
      continue;
    lendle_id pt = ir_type(types, ir_node(nodes, a)->type)->pointee;
    if (pt < 0 || ir_type(types, pt)->is_ptr ||
        ir_type(types, pt)->rec == ir_type(types, n->type)->rec)
      continue;
    if (!one.n)
      one = bools_znew(F->A, F->fn->nodes.n);
    *bools_at(&one, a) = true;
  }
  for (uint32_t e = 0; e < F->fn->nodes.n; e++) {
    const struct lendle_node *n = ir_node(nodes, e);
    int32_t m = -1;
    if (one.n && bools_get(&one, e))
      continue;
    if (n->kind == LENDLE_N_INDEX && (n->flags2 & LENDLE_F2_INDEXED) && n->a >= 0 &&
        !(ir_node(nodes, n->a)->kind == LENDLE_N_ICAST &&
          ir_node(nodes, n->a)->op == LENDLE_C_DECAY))
      m = value_place(F, n->a);
    else if (n->kind == LENDLE_N_BINARY && n->op == LENDLE_B_ADDITIVE && (n->flags & LENDLE_F_PTR))
      m = value_place(F, e);
    else if ((n->kind == LENDLE_N_UNARY && n->op == LENDLE_U_INCDEC && (n->flags & LENDLE_F_PTR)) ||
             (n->kind == LENDLE_N_BINARY && n->op == LENDLE_B_COMPOUND &&
              (n->flags & LENDLE_F_PTR)))
      m = place_of(F, NULL, n->a);
    if (m >= 0)
      ivec_push(F->A, &marks, m);
    if (n->kind == LENDLE_N_BINARY && n->op == LENDLE_B_ASSIGN && (n->flags & LENDLE_F_PTR)) {
      int32_t l = place_of(F, NULL, n->a), r = value_place(F, n->b);
      if (l >= 0 && r >= 0) {
        ivec_push(F->A, &edges, l);
        ivec_push(F->A, &edges, r);
      }
    }
    if (n->kind == LENDLE_N_DECL)
      for (uint32_t i = 0; i + 1 < n->list.n; i += 2) {
        int32_t var = ir_id(n->list, i), init = ir_id(n->list, i + 1);
        lendle_id t = ir_var(F->vars, var)->type;
        if (init < 0 || t < 0 || !ir_type(F->tu->types, t)->is_ptr ||
            ir_type(F->tu->types, t)->is_array)
          continue;
        int32_t r = value_place(F, init);
        if (r >= 0) {
          ivec_push(F->A, &edges, var);
          ivec_push(F->A, &edges, r);
        }
      }
  }
  if (!marks.n)
    return;
  for (uint32_t i = 0; i < marks.n; i++)
    places_at(&F->places, ivec_get(&marks, i))->arr = true;
  for (bool changed = true; changed;) {
    changed = false;
    for (uint32_t i = 0; i + 1 < edges.n; i += 2) {
      int32_t a = ivec_get(&edges, i), b = ivec_get(&edges, i + 1);
      if (places_ref(&F->places, a)->arr != places_ref(&F->places, b)->arr) {
        places_at(&F->places, a)->arr = places_at(&F->places, b)->arr = true;
        changed = true;
      }
    }
  }
  // (places made so far took their flags before the marks: parents come
  // first, so one pass in order sets them again)
  for (uint32_t i = F->fn->vars.n; i < F->places.n; i++)
    elem_flags(F, (int32_t)i);
}

// The variables something in which has its address taken (&w, &w.h,
// an array decaying): a callee may reach them through some other pointer.
lifetimes(r) static void find_escaped(struct LT(fa, r) *F) {
  struct lendle_nodes nodes = F->nodes;
  for (uint32_t e = 0; e < F->fn->nodes.n; e++) {
    const struct lendle_node *n = ir_node(nodes, e);
    if (n->a < 0 || !((n->kind == LENDLE_N_UNARY && n->op == LENDLE_U_ADDR) ||
                      (n->kind == LENDLE_N_ICAST && n->op == LENDLE_C_DECAY)))
      continue;
    int32_t p = place_of(F, NULL, n->a);
    if (p >= 0)
      *u8s_at(&F->escaped, p_root(F, p)) = 1;
  }
}

// Node E assigns, steps or adds to a parameter variable with an exit
// obligation.
lifetimes(r) static void repoint_check(struct LT(fa, r) *F, int32_t e) {
  const struct lendle_node *n = ir_node(F->nodes, e);
  int32_t v = elem_param(F, e);
  if (v < 0 && n->a >= 0 && ir_node(F->nodes, n->a)->kind == LENDLE_N_VAR &&
      !(n->kind == LENDLE_N_BINARY && n->op == LENDLE_B_ADDITIVE))
    v = ir_node(F->nodes, n->a)->var;
  if (v >= 0 && u8s_get(&F->repointed, v))
    err(F, n->loc, LENDLE_D_RepointedParam, 2, var_name(F, v), repoint_obligation(F, v));
}

// The status variables: locals assigned such a call's result, and, in a
// function with a status of its own, the locals it returns (so a constant
// kept in one says which outcome the return is). Only these keep a constant
// as their status; elsewhere a constant would just weigh down the states.
lifetimes(r) static void find_status_vars(struct LT(fa, r) *F) {
  for (int pass = 0; pass < 2; pass++)
    for (uint32_t e = 0; e < F->fn->nodes.n; e++) {
      const struct lendle_node *n = ir_node(F->nodes, e);
      if (pass == 0 && n->kind == LENDLE_N_RETURN && F->self->status && n->a >= 0) {
        int32_t r = n->a;
        while (r >= 0 && (ir_node(F->nodes, r)->kind == LENDLE_N_ICAST ||
                          ir_node(F->nodes, r)->kind == LENDLE_N_FULL))
          r = ir_node(F->nodes, r)->a;
        if (r >= 0 && ir_node(F->nodes, r)->kind == LENDLE_N_VAR && ir_node(F->nodes, r)->var >= 0)
          *u8s_at(&F->stvar, ir_node(F->nodes, r)->var) = 1;
      }
      if (n->kind == LENDLE_N_BINARY && n->op == LENDLE_B_ASSIGN && n->a >= 0 &&
          ir_node(F->nodes, n->a)->kind == LENDLE_N_VAR && ir_node(F->nodes, n->a)->var >= 0)
        status_var_store(F, ir_node(F->nodes, n->a)->var, n->b, pass == 1);
      if (n->kind == LENDLE_N_DECL)
        for (uint32_t i = 0; i + 1 < n->list.n; i += 2)
          if (ir_id(n->list, i) >= 0)
            status_var_store(F, ir_id(n->list, i), ir_id(n->list, i + 1), pass == 1);
    }
  // only a variable that always holds the same test is read as a flag
  for (uint32_t v = 0; v < F->fn->vars.n; v++)
    if (u8s_get(&F->flag_rel, v) == FLAG_PLAIN || u8s_get(&F->flag_rel, v) == FLAG_MIXED)
      *u8s_at(&F->flag_rel, v) = 0;
}

// The effects of call site SITE as they are when it succeeded (failed).
lifetimes(r) static void apply_site(struct LT(fa, r) *F, struct LT(state, r) *S, int32_t site,
                                    uint8_t out) {
  for (uint32_t i = S->stl.n; i-- > 0;) {
    const struct iset *t = vmap_ref(&S->stl, i)->s;
    if (!iset_has(t, -site))
      continue;
    int32_t v = vmap_ref(&S->stl, i)->var, odd = out == OUT_OK ? 0 : 1;
    const struct iset *ls = vm_get(&S->outer, v);
    const struct iset *keep = NULL;
    for (uint32_t k = 0; k < iset_size(ls); k++)
      if (!iset_has(t, iset_get(ls, k) * 2 + odd))
        keep = iset_add(F->A, keep, iset_get(ls, k));
    vm_set(F->A, &S->outer, v, keep);
    vm_erase(&S->stl, v);
  }
  for (uint32_t i = 0; i < S->owned.n; i++) {
    struct ownent *o = ownvec_at(&S->owned, i);
    if (o->ver != site)
      continue;
    uint8_t nb = out == OUT_OK ? o->okb : o->errb;
    if (nb)
      o->bits = nb;
  }
}

// edge_outcome(), for a test of variable VAR (-1: not a variable): a flag
// (`failed = f(..) != 0`) holds a test of the status, so the edge says
// whether that test held, and so what the status was (f12).
lifetimes(r) static uint8_t var_edge_outcome(const struct LT(fa, r) *F,
                                             const struct lendle_block *bb, uint32_t succ,
                                             int32_t var, uint8_t prel, int64_t pk) {
  if (var < 0 || !u8s_get(&F->flag_rel, var))
    return edge_outcome(bb, succ, prel, pk);
  if (bb->case_kind.n || bb->succs.n != 2 || bb->cond_rel == LENDLE_REL_NONE)
    return OUT_UNKNOWN;
  uint8_t rel = succ == 0 ? bb->cond_rel : neg_rel(bb->cond_rel);
  uint8_t truth = outcome(rel_set(rel, bb->cond_k), rel_set(LENDLE_REL_NE, 0));
  if (truth == OUT_UNKNOWN)
    return OUT_UNKNOWN;
  uint8_t frel = truth == OUT_OK ? u8s_get(&F->flag_rel, var) : neg_rel(u8s_get(&F->flag_rel, var));
  return status_outcome(rel_set(frel, i64s_get(&F->flag_k, var)), prel, pk);
}

// Status refinement on the edge to successor `succ`: if the branch tests
// the status of a call with status-correlated effects (`rc = f(&out); if
// (rc) ...`, `if (f(&out) != CURLE_OK)`, `switch (rc)`), its effects are
// what they are on that outcome. The value must have come from that one
// call on every path, and an ownership entry only changes if nothing has
// touched it since the call (its tag says so). In a function that has
// status-correlated effects itself, the test also says what returning the
// variable would mean.
lifetimes(r) static void refine_status(struct LT(fa, r) *F, struct LT(state, r) *S,
                                       int32_t b, uint32_t succ) {
  const struct lendle_block *bb = ir_block(F->blocks, b);
  if (bb->cond_node < 0)
    return;
  const struct lendle_node *cn = ir_node(F->nodes, bb->cond_node);
  const struct iset *st = NULL;
  int32_t var = -1;
  if (cn->kind == LENDLE_N_VAR) {
    if (cn->var < 0 || !ir_var(F->vars, cn->var)->local || ir_var(F->vars, cn->var)->addr_taken)
      return;
    var = cn->var;
    st = vm_get(&S->status, var);
  } else {
    st = val(F, bb->cond_node).status;
  }
  if (var >= 0 && F->self->status && !u8s_get(&F->flag_rel, var)) {
    uint8_t o = edge_outcome(bb, succ, F->self->ok_rel, F->self->ok_k);
    if (o)
      vm_set(F->A, &S->okv, var, iset_one(F->A, o));
  }
  // a constant, or an outcome decided under the same test: an edge the
  // test can't take isn't taken (so `rc = 0; while (!rc) ...` doesn't
  // carry its first pass's rc along the failure edge)
  if (iset_size(st) == 1 && is_konst(iset_get(st, 0))) {
    if (!konst_edge(bb, succ, konst_val(iset_get(st, 0))))
      S->reached = false;
    return;
  }
  if (iset_size(st) == 1 && is_decided(iset_get(st, 0))) {
    int32_t ds = decided_site(iset_get(st, 0));
    const struct LT(sig, r) *dsig = site_sig(F, ds);
    uint8_t eo = var_edge_outcome(F, bb, succ, var, dsig->ok_rel, dsig->ok_k);
    if (eo && eo != decided_out(iset_get(st, 0)))
      S->reached = false;
    return;
  }
  if (iset_size(st) != 1 || iset_get(st, 0) <= 0)
    return;
  int32_t site = iset_get(st, 0);
  const struct LT(sig, r) *cs = site_sig(F, site);
  uint8_t o = var_edge_outcome(F, bb, succ, var, cs->ok_rel, cs->ok_k);
  if (!o)
    return;
  apply_site(F, S, site, o);
  if (var >= 0)
    vm_set(F->A, &S->status, var, iset_one(F->A, decided(site, o)));
}

lifetimes(r) static void refine(struct LT(fa, r) *F, struct LT(state, r) *S,
                                int32_t b, uint32_t succ) {
  refine_null(F, S, b, succ);
  refine_status(F, S, b, succ);
}

// The borrow a parameter tied to parameter t starts with (entry_state):
// of what t points to (which: 0 the parameter itself, 1 what it points
// to, 2 a struct's borrowed fields).
lifetimes(r) static int32_t
    tie_loan(struct LT(fa, r) * F, uint32_t i, int32_t t, int which, bool mut) {
  int32_t tv = ir_id(F->fn->params, t);
  int32_t pv = ir_id(F->fn->params, i);
  return mk_loan(F, -16 - (int32_t)i * 4 - which, ir_var(F->vars, pv)->loc, p_deref(F, tv), mut);
}

// What parameter i points to is a mutable borrow (T *mut(bk) *pp).
lifetimes(r) static bool inner_mut(const struct LT(fa, r) *F, uint32_t i) {
  lendle_id t = ir_id(ir_sig(F->tu->sigs, F->fn->sig)->params, i);
  lendle_id pt = t >= 0 ? ir_type(F->tu->types, t)->pointee : -1;
  return pt >= 0 && ir_type(F->tu->types, pt)->kind == LENDLE_PK_MUT;
}

lifetimes(r) static void entry_state(struct LT(fa, r) *F, struct LT(state, r) *S) {
  const struct lendle_fn *fn = F->fn;
  const struct LT(sig, r) *self = F->self;
  state_clear(S);
  S->reached = true;
  for (uint32_t i = 0; i < fn->params.n; i++) {
    int32_t p = ir_id(fn->params, i);
    struct ann a = var_ann(F, p);
    if (ann_own(&a))
      set_own(F, S, p, INIT, 0);
    // the contract's precondition (struct effect): T *uninit p's owned
    // fields hold nothing yet, nor does *out of T *own *uninit out
    const struct effect *ef = i < self->np ? effects_ref(&self->eff, i) : NULL;
    if (ef && ef->pre == PRE_EMPTY && a.rec >= 0)
      ivec_insert_sorted(F->A, &S->fresh, p);
    if (ef && ef->pre == PRE_EMPTY && ef->out)
      set_own(F, S, p_deref(F, p), UNINIT, 0);
    if (struct_owns(F, &a))
      set_fields(F, S, p, a.rec, INIT, 0, 0, false);
    // (no placeholder for what an owned parameter owns: nothing borrowed
    // from it leaves this function, so no lifetime needs to say how long)
    if (ann_borrow(&a) && i < self->np && !lt_ownp(i32s_get(&self->plt, i)))
      lunion(F, &S->outer, p, iset_one(F->A, mk_param_loan(F, p, i32s_get(&self->plt, i))));
    if (i < self->np)
      for (uint32_t j = 0; j < idlists_ref(&self->pargs, i)->n; j++)
        if (!lt_ownp(idlist_get(idlists_ref(&self->pargs, i), j)))
          lunion(F, &S->inner, p,
                 iset_one(F->A, mk_param_loan(F, p, idlist_get(idlists_ref(&self->pargs, i), j))));
    // T *ref(a) *out: what *out points to has lifetime a
    if (i < self->np && i32s_get(&self->ilt, i) != LT_NONE && !lt_ownp(i32s_get(&self->ilt, i)))
      lunion(F, &S->inner, p, iset_one(F->A, mk_param_loan(F, p, i32s_get(&self->ilt, i))));
    // tied to another parameter (ref(bk)): a borrow of what that one points
    // to, as `p = &bk[0]` in the body would be (Rust's reborrow &*bk), so
    // writing, moving, freeing or reallocating bk while p is in use is an
    // error here, as it is at the caller
    if (i < self->np) {
      if (i32s_get(&self->tie, i) >= 0)
        lunion(F, &S->outer, p,
               iset_one(F->A, tie_loan(F, i, i32s_get(&self->tie, i), 0, a.kind == LENDLE_PK_MUT)));
      if (i32s_get(&self->itie, i) >= 0)
        lunion(F, &S->inner, p,
               iset_one(F->A, tie_loan(F, i, i32s_get(&self->itie, i), 1, inner_mut(F, i))));
      if (i32s_get(&self->atie, i) >= 0)
        lunion(F, &S->inner, p, iset_one(F->A, tie_loan(F, i, i32s_get(&self->atie, i), 2, false)));
    }
    // region memory reached through it belongs to this function's implicit
    // 'region, which outlives the call (a placeholder, like a declared
    // lifetime's)
    if (reaches_region(F, &a))
      lunion(F, &S->inner, p, iset_one(F->A, mk_param_loan(F, p, F->T->s_region)));
  }
}

// Forget what can't matter any more: at the start of block b, a variable
// that isn't live there is never read again before being redefined (or
// going out of scope), so the loans and mark tags its value carried can
// go. So can its ownership entries, unless one still holds a value (INIT),
// which the leak check at the end of its scope needs. Parameters keep
// their ownership entries for the checks at return.
lifetimes(r) static void prune(struct LT(fa, r) *F, struct LT(state, r) *S,
                               int32_t b) {
  // (a field moved out through a borrow that must be put back before the
  // borrow's scope ends keeps its variable's entries, alias included)
  F->vstamp++;
  for (uint32_t i = 0; i < S->owned.n; i++) {
    int32_t op = ord_place(F, ownvec_ref(&S->owned, i)->ord);
    int32_t v = p_root(F, op);
    // (a variable whose address is taken may still be reached through a
    // borrow a temporary holds: c ? &a : &b as an argument)
    if (is_param(F, v) || live_in_has(F, b, v) || (ownvec_ref(&S->owned, i)->bits & INIT) ||
        ir_var(F->vars, v)->addr_taken ||
        ((ownvec_ref(&S->owned, i)->bits & (MOVED | FREED)) && moved_through(F, S, op)))
      *u32s_at(&F->var_stamp, v) = F->vstamp;
  }
  for (uint32_t i = S->same.n; i-- > 0;)
    if (!live_in_has(F, b, vmap_ref(&S->same, i)->var))
      vm_erase(&S->same, vmap_ref(&S->same, i)->var);
  // a dead status variable that has held a call's status keeps what it
  // says while that is one thing: the joins after its last test need it
  // to keep the paths' effects apart (see join_into)
  for (uint32_t i = S->status.n; i-- > 0;)
    if (!live_in_has(F, b, vmap_ref(&S->status, i)->var) &&
        !(u8s_get(&F->stvar, vmap_ref(&S->status, i)->var) &&
          iset_size(vmap_ref(&S->status, i)->s) == 1 &&
          iset_get(vmap_ref(&S->status, i)->s, 0) != 0))
      vm_erase(&S->status, vmap_ref(&S->status, i)->var);
  for (uint32_t i = S->okv.n; i-- > 0;)
    if (!live_in_has(F, b, vmap_ref(&S->okv, i)->var))
      vm_erase(&S->okv, vmap_ref(&S->okv, i)->var);
  for (uint32_t i = S->stl.n; i-- > 0;)
    if (!live_in_has(F, b, vmap_ref(&S->stl, i)->var))
      vm_erase(&S->stl, vmap_ref(&S->stl, i)->var);
  struct LT(vmap, r) *mut(_) maps[4] = {&S->outer, &S->inner, &S->marks, &S->alias};
  for (int m = 0; m < 4; m++) {
    struct LT(vmap, r) *vm = maps[m];
    uint32_t k = 0;
    for (uint32_t i = 0; i < vm->n; i++)
      if (m == 3 ? live_in_has(F, b, p_root(F, vmap_ref(vm, i)->var)) ||
                       u32s_get(&F->var_stamp, p_root(F, vmap_ref(vm, i)->var)) == F->vstamp
                 : live_in_has(F, b, vmap_ref(vm, i)->var) ||
                       (m == 1 && is_retout(F, vmap_ref(vm, i)->var)))
        *vmap_at(vm, k++) = vmap_get(vm, i);
    vmap_truncate(vm, k);
  }
  uint32_t k = 0;
  for (uint32_t i = 0; i < S->owned.n; i++)
    if (u32s_get(&F->var_stamp, p_root(F, ord_place(F, ownvec_ref(&S->owned, i)->ord))) ==
        F->vstamp)
      *ownvec_at(&S->owned, k++) = ownvec_get(&S->owned, i);
  ownvec_truncate(&S->owned, k);
  k = 0;
  for (uint32_t i = 0; i < S->fresh.n; i++) {
    int32_t v = ivec_get(&S->fresh, i);
    if (live_in_has(F, b, v) || u32s_get(&F->var_stamp, v) == F->vstamp || is_param(F, v))
      *ivec_at(&S->fresh, k++) = v;
  }
  ivec_truncate(&S->fresh, k);
  k = 0;
  for (uint32_t i = 0; i < S->zeroed.n; i++)
    if (live_in_has(F, b, ivec_get(&S->zeroed, i)))
      *ivec_at(&S->zeroed, k++) = ivec_get(&S->zeroed, i);
  ivec_truncate(&S->zeroed, k);
}

lifetimes(r) static void run_block(struct LT(fa, r) *F, struct LT(state, r) *S,
                                   int32_t b, bool rep) {
  const struct lendle_block *bb = ir_block(F->blocks, b);
  prune(F, S, b);
  F->reporting = rep;
  uint32_t e0 = u32s_get(&F->estart, b), ne = bb->elems.n, nw = F->nwords;
  // Live-after sets for each element: one backward walk records what each
  // step changed, then the forward walk undoes those changes in turn.
  struct LT(i32s, r) undoDef = {NULL, 0};
  struct LT(i32s, r) undoAdd = {NULL, 0};
  if (rep) {
    undoDef = i32s_new(F->A, ne + 1);
    undoAdd = i32s_new(F->A, ne + 1);
    words_copy(&F->cur, 0, &F->live_out, (uint32_t)b * nw, nw);
    for (uint32_t i = ne; i-- > 0;) {
      *i32s_at(&undoDef, i) = *i32s_at(&undoAdd, i) = -1;
      int32_t d = i32s_get(&F->def_var, e0 + i), g = i32s_get(&F->gen_var, e0 + i);
      if (d >= 0 && bit_test(&F->cur, (uint32_t)d)) {
        *i32s_at(&undoDef, i) = d;
        bit_reset(&F->cur, (uint32_t)d);
      }
      if (g >= 0 && !bit_test(&F->cur, (uint32_t)g)) {
        *i32s_at(&undoAdd, i) = g;
        bit_set(&F->cur, (uint32_t)g);
      }
    }
  }
  F->cur_block = b;
  for (uint32_t i = 0; i < ne; i++) {
    if (rep) {
      if (i32s_get(&undoAdd, i) >= 0)
        bit_reset(&F->cur, (uint32_t)i32s_get(&undoAdd, i));
      if (i32s_get(&undoDef, i) >= 0)
        bit_set(&F->cur, (uint32_t)i32s_get(&undoDef, i));
      F->has_live_after = true;
    }
    F->cur_idx = i;
    F->def_cur = i32s_get(&F->def_var, e0 + i);
    transfer(F, S, ir_elem(bb->elems, i));
  }
  F->has_live_after = false;
  F->cur_block = -1;
  // An empty set means the same as none; drop them so states stay small.
  vm_drop_empty(&S->outer);
  vm_drop_empty(&S->inner);
  vm_drop_empty(&S->marks);
  vm_drop_empty(&S->alias);
  vm_drop_empty(&S->same);
  vm_drop_empty(&S->okv);
  F->def_cur = -1;
  F->reporting = false;
}

lifetimes(r) static void dump_state(struct LT(fa, r) *F, const struct LT(state, r) *S,
                                    int32_t b, const char *what) {
  fprintf(stderr, "  [B%d] %s:", b, what);
  for (uint32_t i = 0; i < S->owned.n; i++) {
    const struct ownent *o = ownvec_ref(&S->owned, i);
    fprintf(stderr, " %s=%d", place_name(F, ord_place(F, o->ord)), o->bits);
    if (o->ver) // tagged by a call site: bits on success/failure
      fprintf(stderr, "@%d(%d/%d)", o->ver, o->okb, o->errb);
  }
  for (uint32_t i = 0; i < S->status.n; i++) {
    fprintf(stderr, " %s#{", var_name(F, vmap_ref(&S->status, i)->var));
    const struct iset *s = vmap_ref(&S->status, i)->s;
    for (uint32_t k = 0; k < iset_size(s); k++)
      fprintf(stderr, "%d,", iset_get(s, k));
    fprintf(stderr, "}");
  }
  for (uint32_t i = 0; i < S->outer.n; i++) {
    fprintf(stderr, " %s:{", var_name(F, vmap_ref(&S->outer, i)->var));
    const struct iset *s = vmap_ref(&S->outer, i)->s;
    for (uint32_t k = 0; k < iset_size(s); k++)
      fprintf(stderr, "%d,", iset_get(s, k));
    fprintf(stderr, "}");
  }
  for (uint32_t i = 0; i < S->inner.n; i++) {
    fprintf(stderr, " %s^{", var_name(F, vmap_ref(&S->inner, i)->var));
    const struct iset *s = vmap_ref(&S->inner, i)->s;
    for (uint32_t k = 0; k < iset_size(s); k++)
      fprintf(stderr, "%d,", iset_get(s, k));
    fprintf(stderr, "}");
  }
  fprintf(stderr, " regions=%u\n", S->regions.n);
}

// The edge state slot for (b, its successor number k): duplicate successors
// share the slot of the first.
lifetimes(r) static uint32_t edge_slot(const struct LT(fa, r) *F,
                                       const struct LT(u32s, r) *slot0, int32_t b, uint32_t k) {
  struct lendle_list succs = ir_block(F->blocks, b)->succs;
  for (uint32_t j = 0; j < k; j++)
    if (ir_id(succs, j) == ir_id(succs, k))
      return u32s_get(slot0, b) + j;
  return u32s_get(slot0, b) + k;
}

lifetimes(r) static uint32_t pred_slot(const struct LT(fa, r) *F,
                                       const struct LT(u32s, r) *slot0, int32_t p, int32_t b) {
  struct lendle_list succs = ir_block(F->blocks, p)->succs;
  for (uint32_t j = 0; j < succs.n; j++)
    if (ir_id(succs, j) == b)
      return u32s_get(slot0, p) + j;
  return u32s_get(slot0, p);
}

// The state at the start of block b: the join of its incoming edges.
lifetimes(r) static void in_of(struct LT(fa, r) *F, struct LT(state, r) *in,
                               const struct LT(states, r) *slots,
                               const struct LT(u32s, r) *slot0, int32_t b, bool *mismatch,
                               int32_t *diffMin) {
  double t0 = F->T->profile ? prof_now() : 0;
  if (b == F->fn->entry) {
    entry_state(F, in);
  } else {
    state_clear(in);
    bool first = true;
    uint32_t firstSlot = 0;
    struct lendle_list preds = ir_block(F->blocks, b)->preds;
    for (uint32_t k = 0; k < preds.n; k++) {
      int32_t p = ir_id(preds, k);
      if (p < 0)
        continue;
      uint32_t s = pred_slot(F, slot0, p, b);
      if (!states_ref(slots, s)->reached)
        continue;
      if (first) {
        firstSlot = s;
        first = false;
      } else if (mismatch &&
                 !ivec_eq(&states_ref(slots, firstSlot)->regions, &states_ref(slots, s)->regions)) {
        *mismatch = true;
        const struct LT(ivec, r) *ra = &states_ref(slots, firstSlot)->regions;
        const struct LT(ivec, r) *rb = &states_ref(slots, s)->regions;
        for (uint32_t i = 0; i < ra->n; i++) {
          bool inb = false;
          for (uint32_t j = 0; j < rb->n; j++)
            if (ivec_get(rb, j) == ivec_get(ra, i))
              inb = true;
          if (!inb && (*diffMin < 0 || ivec_get(ra, i) < *diffMin))
            *diffMin = ivec_get(ra, i);
        }
        for (uint32_t j = 0; j < rb->n; j++) {
          bool ina = false;
          for (uint32_t i = 0; i < ra->n; i++)
            if (ivec_get(ra, i) == ivec_get(rb, j))
              ina = true;
          if (!ina && (*diffMin < 0 || ivec_get(rb, j) < *diffMin))
            *diffMin = ivec_get(rb, j);
        }
      }
      join_into(F, in, states_ref(slots, s));
    }
  }
  if (F->T->profile)
    prof_add(P_JOIN, prof_now() - t0);
}

// Push the state at the end of b along its edges; whether any edge
// changed. A successor whose edge changed is marked dirty.
lifetimes(r) static bool propagate(struct LT(fa, r) *F, const struct LT(state, r) *out,
                                   struct LT(states, r) *slots, const struct LT(u32s, r) *slot0,
                                   struct LT(state, r) *es, struct LT(state, r) *j,
                                   int32_t b, struct LT(u8s, r) *dirty) {
  double t0 = F->T->profile ? prof_now() : 0;
  bool changed = false;
  struct lendle_list succs = ir_block(F->blocks, b)->succs;
  for (uint32_t k = 0; k < succs.n; k++) {
    if (ir_id(succs, k) < 0)
      continue;
    state_copy(F->A, es, out);
    refine(F, es, b, k);
    uint32_t s = edge_slot(F, slot0, b, k);
    if (!states_ref(slots, s)->reached) {
      state_swap(states_at(slots, s), es);
      changed = true;
      *u8s_at(dirty, ir_id(succs, k)) = 1;
    } else {
      state_copy(F->A, j, states_at(slots, s));
      if (join_into(F, j, es) && !state_eq(j, states_at(slots, s))) {
        state_swap(states_at(slots, s), j);
        changed = true;
        *u8s_at(dirty, ir_id(succs, k)) = 1;
      }
    }
  }
  if (F->T->profile)
    prof_add(P_JOIN, prof_now() - t0);
  return changed;
}

// The children of node e whose values its own evaluation reads.
lifetimes(r) static void push_children(const struct LT(fa, r) * F, struct LT(ivec, r) * stk,
                                       int32_t e) {
  const struct lendle_node *n = ir_node(F->nodes, e);
  if (n->a >= 0)
    ivec_push(F->A, stk, n->a);
  if (n->b >= 0)
    ivec_push(F->A, stk, n->b);
  uint32_t first = 0, step = 1;
  if (n->kind == LENDLE_N_CALL)
    step = 2; // (argument, location) pairs
  else if (n->kind == LENDLE_N_DECL) {
    first = 1; // (variable, initializer) pairs
    step = 2;
  } else if (n->kind != LENDLE_N_INITLIST)
    return;
  for (uint32_t i = first; i < n->list.n; i += step)
    if (ir_id(n->list, i) >= 0)
      ivec_push(F->A, stk, ir_id(n->list, i));
}

// exports[y]: the blocks that read values computed in block y (the arms
// of c ? a : b are evaluated in blocks of their own), so they are re-run
// when y is.
lifetimes(r) static struct LT(ivecs, r) compute_exports(struct LT(fa, r) *F) {
  const struct lendle_fn *fn = F->fn;
  const struct arena *A = F->A;
  struct LT(i32s, r) eb = i32s_new(A, fn->nodes.n + 1);
  i32s_fill(&eb, 0xff);
  for (uint32_t b = 0; b < fn->blocks.n; b++)
    for (uint32_t i = 0; i < ir_block(fn->blocks, b)->elems.n; i++)
      if (ir_elem(ir_block(fn->blocks, b)->elems, i)->kind == LENDLE_E_STMT)
        *i32s_at(&eb, ir_elem(ir_block(fn->blocks, b)->elems, i)->node) = (int32_t)b;
  struct LT(ivecs, r) ex = ivecs_znew(A, fn->blocks.n + 1);
  struct LT(ivec, r) stk = {NULL, 0, 0};
  for (uint32_t x = 0; x < fn->blocks.n; x++)
    for (uint32_t i = 0; i < ir_block(fn->blocks, x)->elems.n; i++) {
      if (ir_elem(ir_block(fn->blocks, x)->elems, i)->kind != LENDLE_E_STMT)
        continue;
      ivec_clear(&stk);
      push_children(F, &stk, ir_elem(ir_block(fn->blocks, x)->elems, i)->node);
      while (stk.n) {
        int32_t c = ivec_pop(&stk);
        if (i32s_get(&eb, c) < 0) {
          push_children(F, &stk, c);
          continue;
        }
        int32_t y = i32s_get(&eb, c);
        if (y == (int32_t)x)
          continue;
        bool seen = false;
        for (uint32_t k = 0; k < ivecs_ref(&ex, y)->n && !seen; k++)
          seen = ivec_get(ivecs_at(&ex, y), k) == (int32_t)x;
        if (!seen)
          ivec_push(A, ivecs_at(&ex, y), (int32_t)x);
      }
    }
  return ex;
}

lifetimes(r) static void dataflow(struct LT(fa, r) *F) {
  const struct lendle_fn *fn = F->fn;
  const struct arena *A = F->A;
  struct LT(u32s, r) slot0 = u32s_new(A, fn->blocks.n + 1);
  uint32_t nslots = 0;
  for (uint32_t b = 0; b < fn->blocks.n; b++) {
    *u32s_at(&slot0, b) = nslots;
    nslots += ir_block(fn->blocks, b)->succs.n;
  }
  struct LT(states, r) slots = states_znew(A, nslots + 1);
  struct LT(state, r) S, es, j;
  memset(&S, 0, sizeof S);
  memset(&es, 0, sizeof es);
  memset(&j, 0, sizeof j);

  double t0 = prof_now();
  struct LT(ivecs, r) exports = compute_exports(F);
  // a worklist in reverse post-order: a block is re-run when an incoming
  // edge (or a block whose values it reads) changed
  struct LT(u8s, r) dirty = u8s_new(A, fn->blocks.n + 1);
  u8s_fill(&dirty, 1);
  bool changed = true;
  // The transfer functions only add (bits, loans), so this settles; the
  // limit is a guard, and hitting it is reported, not silently ignored.
  // A fact can take one sweep per step it travels against the loop's
  // direction, through variables, places (b->f0 = b->f1; ...) or loans,
  // so the limit grows with all three (places and loans as they appear).
  uint32_t iter = 0;
  while (changed && iter++ < 1000 + 4 * fn->vars.n + 2 * F->places.n + F->loans.n) {
    changed = false;
    for (uint32_t i = 0; i < F->order.n; i++) {
      int32_t b = ivec_get(&F->order, i);
      if (!u8s_get(&dirty, b))
        continue;
      *u8s_at(&dirty, b) = 0;
      in_of(F, &S, &slots, &slot0, b, NULL, NULL);
      if (!S.reached)
        continue;
      run_block(F, &S, b, false);
      propagate(F, &S, &slots, &slot0, &es, &j, b, &dirty);
      for (uint32_t k = 0; k < ivecs_ref(&exports, b)->n; k++)
        *u8s_at(&dirty, ivec_get(ivecs_at(&exports, b), k)) = 1;
    }
    for (uint32_t i = 0; i < F->order.n && !changed; i++)
      changed = u8s_get(&dirty, ivec_get(&F->order, i));
  }
  double t1 = prof_now();
  if (F->T->profile)
    prof_add(P_FIX, t1 - t0);
  if (changed)
    diag_error(F->D, fn->rbrace, LENDLE_D_GaveUp, 1, ir_str(F->tu->strs, fn->name), NULL);

  // reporting pass
  int32_t diffMin = -1;
  for (uint32_t i = 0; i < F->order.n; i++) {
    int32_t b = ivec_get(&F->order, i);
    const struct lendle_block *bb = ir_block(fn->blocks, b);
    bool mismatch = false;
    in_of(F, &S, &slots, &slot0, b, &mismatch, &diffMin);
    if (!S.reached)
      continue;
    if (mismatch && b != fn->exit && !F->reported_mismatch) {
      F->reported_mismatch = true;
      lendle_loc loc = bb->first_loc;
      if (!loc)
        loc = bb->term_loc;
      if (!loc)
        for (uint32_t k = 0; k < bb->preds.n; k++) {
          int32_t p = ir_id(bb->preds, k);
          if (p >= 0 && ir_block(fn->blocks, p)->term_loc) {
            loc = ir_block(fn->blocks, p)->term_loc;
            break;
          }
        }
      F->reporting = true;
      if (err(F, loc, LENDLE_D_RegionMismatch, 0, NULL, NULL) && diffMin >= 0)
        note(F, (lendle_loc)ivec_get(&F->region_locs, diffMin), LENDLE_N_Info, 1,
             "this region is open on one path but not the other");
      F->reporting = false;
    }
    if (F->T->debug)
      dump_state(F, &S, b, "in");
    run_block(F, &S, b, true);
    if (F->T->debug)
      dump_state(F, &S, b, "out");
    // The checks at return see the state on the edge to the exit, with
    // its null test applied: `if (p) { free(p); }` ending a function
    // leaves p null on the other edge, not leaked.
    for (uint32_t k = 0; k < bb->succs.n && !bb->no_return; k++) {
      if (ir_id(bb->succs, k) != fn->exit || edge_slot(F, &slot0, b, k) != u32s_get(&slot0, b) + k)
        continue;
      state_copy(A, &es, &S);
      refine(F, &es, b, k);
      F->reporting = true;
      exit_checks(F, &es, b);
      F->reporting = false;
    }
  }
  if (F->T->profile)
    prof_add(P_REPORT, prof_now() - t1);
}

// An expression whose value is a fresh owned pointer: a call to a
// function returning own (malloc, strdup, ...), through casts and ?:.
// realpath(path, NULL) and the like (B_NULLOWN): a call whose result is
// owned because it was given NULL for its buffer.
lifetimes(r) static bool null_own_call(const struct LT(fa, r) *F, int32_t e) {
  const struct lendle_node *n = ir_node(F->nodes, e);
  if (n->kind != LENDLE_N_CALL || n->sig < 0)
    return false;
  const struct LT(sig, r) *sg = sigs_ref(F->sigs, n->sig);
  if (sg->builtin != B_NULLOWN || sg->null_own < 0 || (uint32_t)sg->null_own >= n->list.n / 2)
    return false;
  return (ir_node(F->nodes, ir_id(n->list, 2 * (uint32_t)sg->null_own))->flags & LENDLE_F_NPC) != 0;
}

lifetimes(r) static bool owned_source(const struct LT(fa, r) *F, int32_t e) {
  while (e >= 0) {
    const struct lendle_node *n = ir_node(F->nodes, e);
    if (n->kind == LENDLE_N_CALL)
      return n->sig >= 0 && (ann_own(&sigs_ref(F->sigs, n->sig)->ret) || null_own_call(F, e));
    if (n->kind == LENDLE_N_COND)
      return owned_source(F, n->a) || owned_source(F, n->b);
    bool cast = (n->kind == LENDLE_N_ICAST || n->kind == LENDLE_N_ECAST) &&
                (n->op == LENDLE_C_NOOP || n->op == LENDLE_C_BITCAST || n->op == LENDLE_C_OTHER);
    if (!cast && n->kind != LENDLE_N_FULL)
      return false;
    e = n->a;
  }
  return false;
}

// An expression whose value is a shared borrow: a ref variable, field or
// call result, a string literal, or arithmetic on one of those.
// Place node e lies in memory reached through a shared pointer: p[i],
// *p, p->f, (p->a).b with p a shared source.
lifetimes(r) static bool behind_shared(const struct LT(fa, r) *F, int32_t e) {
  while (e >= 0) {
    const struct lendle_node *n = ir_node(F->nodes, e);
    if (n->kind == LENDLE_N_FULL || (n->kind == LENDLE_N_ICAST && n->op == LENDLE_C_NOOP)) {
      e = n->a;
      continue;
    }
    if (n->kind == LENDLE_N_MEMBER) {
      if (n->op)
        return shared_source(F, n->a);
      e = n->a;
      continue;
    }
    if (n->kind == LENDLE_N_INDEX || (n->kind == LENDLE_N_UNARY && n->op == LENDLE_U_DEREF))
      return shared_source(F, n->a);
    return false;
  }
  return false;
}

// The pointer read by *e or e[i] is itself a shared borrow: e is a
// parameter whose contract says its pointee is `ref` (`T *ref(a) *pp`
// in a header, the definition plain).
lifetimes(r) static bool shared_slot(const struct LT(fa, r) *F, int32_t e) {
  while (e >= 0 && (ir_node(F->nodes, e)->kind == LENDLE_N_ICAST ||
                    ir_node(F->nodes, e)->kind == LENDLE_N_FULL))
    e = ir_node(F->nodes, e)->a;
  if (e < 0 || ir_node(F->nodes, e)->kind != LENDLE_N_VAR || ir_node(F->nodes, e)->var < 0)
    return false;
  const struct lendle_var *v = ir_var(F->vars, ir_node(F->nodes, e)->var);
  if (v->param >= 0 && (uint32_t)v->param < F->self->np && v->local)
    return anns_ref(&F->self->params, v->param)->inner_kind == LENDLE_PK_REF;
  return false;
}

lifetimes(r) static bool shared_source(const struct LT(fa, r) *F, int32_t e) {
  while (e >= 0) {
    const struct lendle_node *n = ir_node(F->nodes, e);
    switch (n->kind) {
    case LENDLE_N_ICAST:
    case LENDLE_N_ECAST:
    case LENDLE_N_FULL:
      e = n->a;
      continue;
    case LENDLE_N_STRING:
      return true;
    case LENDLE_N_UNARY:
      // &p[i], &p->f, &*p, &p->a.b: an address inside what a shared
      // pointer points to is a shared borrow, as p + i is
      if (n->op == LENDLE_U_ADDR)
        return behind_shared(F, n->a);
      if (n->op == LENDLE_U_DEREF && shared_slot(F, n->a))
        return true;
      goto by_type;
    case LENDLE_N_INDEX:
      if (shared_slot(F, n->a))
        return true;
      goto by_type;
    case LENDLE_N_COND:
      return shared_source(F, n->a) || shared_source(F, n->b);
    case LENDLE_N_BINARY:
      if (n->op == LENDLE_B_ADDITIVE)
        return shared_source(F, n->a) || shared_source(F, n->b);
      if (n->op == LENDLE_B_COMMA || n->op == LENDLE_B_ASSIGN)
        return shared_source(F, n->b);
      return false;
    case LENDLE_N_CALL: {
      if (n->sig < 0)
        return false;
      const struct LT(sig, r) *sg = sigs_ref(F->sigs, n->sig);
      struct ann r = sg->ret;
      if (r.is_ptr && r.kind == LENDLE_PK_REF)
        return true;
      // strchr, memchr, strstr...: libc takes const char * and hands back
      // char * into it; that is still a shared borrow if the argument was
      if (sg->builtin != B_SEARCH)
        return false;
      for (uint32_t k = 0; k < n->list.n / 2 && k < sg->np; k++)
        if (anns_ref(&sg->params, k)->is_ptr && anns_ref(&sg->params, k)->pointee_const &&
            shared_source(F, ir_id(n->list, 2 * k)))
          return true;
      return false;
    }
    default:
    by_type: {
      struct ann a = node_ann(F, e);
      return a.is_ptr && !a.is_array && a.kind == LENDLE_PK_REF;
    }
    }
  }
  return false;
}

// ---------------------------------------------------------------------------
// Raw pointers (docs/core.md, "Raw pointers"): which expressions are raw,
// by their annotations (a raw variable, field, parameter or result, or a
// cast to raw), and the checks that only unsafe code dereferences one or
// makes a borrow or an owner of one.

// The annotation of lvalue e as declared: a variable's (defaults and
// inference applied), a field's, else its type's.
lifetimes(r) static struct ann decl_ann(const struct LT(fa, r) *F, int32_t e) {
  const struct lendle_node *n = ir_node(F->nodes, e);
  if (n->kind == LENDLE_N_VAR && n->var >= 0)
    return var_ann(F, n->var);
  if (n->kind == LENDLE_N_MEMBER && n->field >= 0)
    return type_ann(F, ir_field(F->tu->fields, n->field)->type);
  return type_ann(F, n->type);
}

lifetimes(r) static bool raw_lval(const struct LT(fa, r) *F, int32_t e) {
  if (e < 0)
    return false;
  struct ann a = decl_ann(F, e);
  return ann_raw(&a) && !a.is_array;
}

// The value of e is a raw pointer: a raw lvalue read, a cast to raw, a
// raw result, or arithmetic, casts and `?:` of one, through an integer
// and back included (`UNTAG(p)->f`, b16). The walk is bounded, and at the
// bound the answer is "raw" (b18: fail closed).
lifetimes(r) static bool raw_source_b(const struct LT(fa, r) *F, int32_t e, int *budget) {
  struct lendle_nodes nodes = F->nodes;
  while (e >= 0) {
    if ((*budget)-- <= 0)
      return true;
    const struct lendle_node *n = ir_node(nodes, e);
    if (n->flags & LENDLE_F_INT) {
      // an integer computed from a raw pointer ((uintptr_t)p & ~1)
      switch (n->kind) {
      case LENDLE_N_ICAST:
      case LENDLE_N_ECAST:
        if (n->op == LENDLE_C_LTOR)
          return false; // (kept in an integer variable: not followed, h23)
        e = n->a;
        continue;
      case LENDLE_N_FULL:
      case LENDLE_N_UNARY:
        e = n->a;
        continue;
      case LENDLE_N_BINARY:
        if (n->op == LENDLE_B_COMMA || n->op == LENDLE_B_ASSIGN || n->op == LENDLE_B_COMPOUND) {
          e = n->b;
          continue;
        }
        if (raw_source_b(F, n->a, budget))
          return true;
        e = n->b;
        continue;
      case LENDLE_N_COND:
        if (raw_source_b(F, n->a, budget))
          return true;
        e = n->b;
        continue;
      default:
        return false;
      }
    }
    switch (n->kind) {
    case LENDLE_N_ICAST:
    case LENDLE_N_ECAST:
      if (n->op == LENDLE_C_LTOR)
        return raw_lval(F, n->a);
      if (n->kind == LENDLE_N_ECAST) {
        // (T *raw)p is raw; (T *own)r is an owner (a conversion, checked
        // at the cast)
        struct ann ca = type_ann(F, n->type);
        if (ann_raw(&ca))
          return true;
        if (ca.is_ptr && ca.kind != LENDLE_PK_NONE)
          return false;
      }
      // (an integer made a pointer: what the integer was computed from)
      if (n->op == LENDLE_C_OTHER && n->a >= 0 && (ir_node(nodes, n->a)->flags & LENDLE_F_INT)) {
        e = n->a;
        continue;
      }
      if (n->op != LENDLE_C_NOOP && n->op != LENDLE_C_BITCAST)
        return false;
      e = n->a;
      continue;
    case LENDLE_N_FULL:
      e = n->a;
      continue;
    case LENDLE_N_COND:
      if (raw_source_b(F, n->a, budget))
        return true;
      e = n->b;
      continue;
    case LENDLE_N_BINARY:
      if (n->op == LENDLE_B_ADDITIVE && (n->flags & LENDLE_F_PTR)) {
        e = (ir_node(nodes, n->a)->flags & LENDLE_F_PTR) ? n->a : n->b;
        continue;
      }
      if (n->op == LENDLE_B_COMMA) {
        e = n->b;
        continue;
      }
      // (a = b = x: the value is x's, as the dataflow reads it)
      if (n->op == LENDLE_B_ASSIGN) {
        e = n->b;
        continue;
      }
      if (n->op == LENDLE_B_COMPOUND)
        return raw_lval(F, n->a);
      return false;
    case LENDLE_N_UNARY:
      return n->op == LENDLE_U_INCDEC && (n->flags & LENDLE_F_PTR) && raw_lval(F, n->a);
    case LENDLE_N_CALL:
      return n->sig >= 0 && ann_raw(&sigs_ref(F->sigs, n->sig)->ret);
    default:
      return false;
    }
  }
  return false;
}

lifetimes(r) static bool raw_source(const struct LT(fa, r) *F, int32_t e) {
  int budget = 256;
  return raw_source_b(F, e, &budget);
}

// e as written, for messages: n->prev, *pp, list->tail->next, f().
lifetimes(r) static void expr_text(const struct LT(fa, r) *F, struct LT(sbuf, r) *b, int32_t e,
                                   int depth) {
  struct lendle_nodes nodes = F->nodes;
  if (e < 0 || depth > 16) {
    sb_add(F->A, b, "...");
    return;
  }
  const struct lendle_node *n = ir_node(nodes, e);
  switch (n->kind) {
  case LENDLE_N_VAR:
    sb_add(F->A, b, n->var >= 0 ? var_name(F, n->var) : "?");
    return;
  case LENDLE_N_ICAST:
  case LENDLE_N_ECAST:
  case LENDLE_N_FULL:
    expr_text(F, b, n->a, depth + 1);
    return;
  case LENDLE_N_MEMBER:
    expr_text(F, b, n->a, depth + 1);
    sb_add(F->A, b, n->op ? "->" : ".");
    sb_add(F->A, b,
           n->field >= 0 ? ir_str(F->tu->strs, ir_field(F->tu->fields, n->field)->name) : "?");
    return;
  case LENDLE_N_UNARY:
    sb_add(F->A, b, n->op == LENDLE_U_DEREF ? "*" : n->op == LENDLE_U_ADDR ? "&" : "");
    expr_text(F, b, n->a, depth + 1);
    if (n->op == LENDLE_U_INCDEC)
      sb_add(F->A, b, "++");
    return;
  case LENDLE_N_INDEX:
    expr_text(F, b, n->a, depth + 1);
    sb_add(F->A, b, "[]");
    return;
  case LENDLE_N_BINARY:
    if (n->op == LENDLE_B_ADDITIVE) {
      expr_text(F, b, n->a, depth + 1);
      sb_add(F->A, b, " + ...");
      return;
    }
    if (n->op == LENDLE_B_COMMA || n->op == LENDLE_B_ASSIGN) {
      expr_text(F, b, n->op == LENDLE_B_COMMA ? n->b : n->a, depth + 1);
      return;
    }
    // (an integer computed from a pointer, (uintptr_t)p & ~1: the pointer)
    if (n->flags & LENDLE_F_INT) {
      expr_text(F, b, n->a, depth + 1);
      return;
    }
    break;
  case LENDLE_N_COND:
    sb_add(F->A, b, "... ? ");
    expr_text(F, b, n->a, depth + 1);
    sb_add(F->A, b, " : ");
    expr_text(F, b, n->b, depth + 1);
    return;
  case LENDLE_N_CALL:
    sb_add(F->A, b, n->sig >= 0 ? ir_str(F->tu->strs, sigs_ref(F->sigs, n->sig)->name) : "(*f)");
    sb_add(F->A, b, "(...)");
    return;
  case LENDLE_N_STRING:
    sb_add(F->A, b, "\"...\"");
    return;
  default:
    break;
  }
  sb_add(F->A, b, "...");
}

lifetimes(r) static void slot_convert(struct LT(fa, r) *F, const struct ann *to, int32_t value,
                                      lendle_loc loc);

lifetimes(r) static void raw_convert(struct LT(fa, r) *F, const struct ann *to, int32_t value,
                                     lendle_loc loc) {
  slot_convert(F, to, value, loc);
  if (!to->is_ptr || to->fn_ptr || to->is_array || ann_raw(to) || value < 0 ||
      !(ir_node(F->nodes, value)->flags & LENDLE_F_PTR) || !raw_source(F, value))
    return;
  struct LT(sbuf, r) b = {NULL, 0, 0};
  expr_text(F, &b, value, 0);
  diag_error(F->D, loc, LENDLE_D_RawConvert, 2, b.s, ann_own(to) ? "an owner" : "a borrow");
}

// Slots (h77-h79): a pointer to a pointer carries the kind of the pointer
// it points to, as Rust's `&mut *mut T` and `&mut &T` are different types.
// slot_kind gives the kind of the slot pointer value e points to
// (`&l->tail`: raw; a `T *own *` variable: own; a decayed array of raw
// pointers: raw), or -1 when e isn't one lendle can name (NULL, `void *`).
lifetimes(r) static int slot_kind(const struct LT(fa, r) *F, int32_t e, int *budget) {
  struct lendle_nodes nodes = F->nodes;
  while (e >= 0 && (*budget)-- > 0) {
    const struct lendle_node *n = ir_node(nodes, e);
    switch (n->kind) {
    case LENDLE_N_ICAST:
    case LENDLE_N_ECAST:
      if (n->op == LENDLE_C_LTOR) {
        struct ann a = decl_ann(F, n->a);
        return a.slot && !a.is_array ? a.inner_kind : -1;
      }
      if (n->op == LENDLE_C_DECAY) {
        struct ann a = decl_ann(F, n->a);
        return a.is_array && a.is_ptr && !a.fn_ptr ? a.kind : -1;
      }
      if (n->kind == LENDLE_N_ECAST) {
        // a cast to an annotated slot is a conversion, checked at the cast
        struct ann ca = type_ann(F, n->type);
        if (ca.slot)
          return ca.inner_kind;
      }
      if (n->op != LENDLE_C_NOOP && n->op != LENDLE_C_BITCAST)
        return -1;
      e = n->a;
      continue;
    case LENDLE_N_FULL:
      e = n->a;
      continue;
    case LENDLE_N_COND: {
      int a = slot_kind(F, n->a, budget), b = slot_kind(F, n->b, budget);
      return a == LENDLE_PK_RAW || b == LENDLE_PK_RAW ? LENDLE_PK_RAW : a >= 0 ? a : b;
    }
    case LENDLE_N_BINARY:
      if (n->op == LENDLE_B_ADDITIVE && (n->flags & LENDLE_F_PTR)) {
        e = (ir_node(nodes, n->a)->flags & LENDLE_F_PTR) ? n->a : n->b;
        continue;
      }
      if (n->op == LENDLE_B_COMMA || n->op == LENDLE_B_ASSIGN) {
        e = n->b;
        continue;
      }
      return -1;
    case LENDLE_N_UNARY:
      if (n->op == LENDLE_U_ADDR) {
        struct ann a = decl_ann(F, n->a);
        return a.is_ptr && !a.is_array && !a.fn_ptr ? a.kind : -1;
      }
      return -1;
    case LENDLE_N_CALL:
      return n->sig >= 0 && sigs_ref(F->sigs, n->sig)->ret.slot
                 ? sigs_ref(F->sigs, n->sig)->ret.inner_kind
                 : -1;
    default:
      return -1;
    }
  }
  return -1;
}

lifetimes(r) static const char *ref(r) slot_word(int k, bool one) {
  if (k == LENDLE_PK_RAW)
    return one ? "a raw one" : "a raw pointer";
  if (k == LENDLE_PK_OWN)
    return one ? "an owned one" : "an owned pointer";
  return one ? "a borrowed one" : "a borrowed pointer";
}

// Value converted to a slot pointer type `to`: a raw slot against an
// owned or borrowed one, either way round, needs unsafe ([raw-deref]).
lifetimes(r) static void slot_convert(struct LT(fa, r) *F, const struct ann *to, int32_t value,
                                      lendle_loc loc) {
  if (!to->is_ptr || to->fn_ptr || to->is_array || !to->slot)
    return;
  int budget = 256;
  int k = slot_kind(F, value, &budget);
  if (k < 0 || (k == LENDLE_PK_RAW) == (to->inner_kind == LENDLE_PK_RAW))
    return;
  struct LT(sbuf, r) b = {NULL, 0, 0};
  expr_text(F, &b, value, 0);
  char what[96];
  snprintf(what, sizeof what, "%s, but is used here as a pointer to %s", slot_word(k, false),
           slot_word(to->inner_kind, true));
  diag_error(F->D, loc, LENDLE_D_RawSlot, 2, b.s, what);
}

// The fields of struct rec given by initializer list il (C order, as
// init_list reads them).
lifetimes(r) static void raw_init(struct LT(fa, r) *F, const struct ann *a, int32_t il,
                                  lendle_loc loc, int depth) {
  struct lendle_nodes nodes = F->nodes;
  struct lendle_list inits = ir_node(nodes, il)->list;
  if (depth > 64)
    return;
  if (a->is_array) {
    struct ann ea = *a;
    ea.is_array = false;
    for (uint32_t i = 0; i < inits.n; i++) {
      if (ir_node(nodes, ir_id(inits, i))->kind == LENDLE_N_INITLIST)
        raw_init(F, &ea, ir_id(inits, i), loc, depth + 1);
      else
        raw_convert(F, &ea, ir_id(inits, i),
                    ir_node(nodes, ir_id(inits, i))->loc ? ir_node(nodes, ir_id(inits, i))->loc
                                                         : loc);
    }
    return;
  }
  if (a->is_ptr || a->rec < 0)
    return;
  const struct lendle_record *rec = ir_record(F->tu->records, a->rec);
  if (!rec->has_def || rec->is_union)
    return;
  for (uint32_t k = 0, i = 0; k < rec->fields.n && i < inits.n; k++) {
    int32_t init = ir_id(inits, i++);
    struct ann fa = type_ann(F, ir_field(F->tu->fields, ir_id(rec->fields, k))->type);
    lendle_loc l = ir_node(nodes, init)->loc ? ir_node(nodes, init)->loc : loc;
    if (ir_node(nodes, init)->kind == LENDLE_N_INITLIST)
      raw_init(F, &fa, init, l, depth + 1);
    else
      raw_convert(F, &fa, init, l);
  }
}

// Every dereference of a raw pointer, and every borrow or owner made of
// one, is an error outside unsafe code ([raw-deref]; unsafe blocks and
// statements quiet it by location). Read off the annotations, so dead
// code is held to it too, as in Rust.
lifetimes(r) static void check_raw(struct LT(fa, r) *F) {
  const struct lendle_fn *fn = F->fn;
  struct lendle_nodes nodes = F->nodes;
  for (uint32_t i = 0; i < fn->nodes.n; i++) {
    const struct lendle_node *n = ir_node(nodes, i);
    // (only values that aren't plainly a raw lvalue's: those know it)
    if ((n->flags & LENDLE_F_PTR) && !(n->flags & LENDLE_F_NPC) &&
        (n->kind == LENDLE_N_ECAST || n->kind == LENDLE_N_BINARY || n->kind == LENDLE_N_COND) &&
        raw_source(F, (int32_t)i)) {
      if (!F->rawn.n)
        F->rawn = u8s_znew(F->A, fn->nodes.n + 1);
      *u8s_at(&F->rawn, i) = 1;
    }
    int32_t base = -1;
    if ((n->kind == LENDLE_N_MEMBER && n->op) || n->kind == LENDLE_N_INDEX ||
        (n->kind == LENDLE_N_UNARY && n->op == LENDLE_U_DEREF))
      base = n->a;
    if (base >= 0 && raw_source(F, base)) {
      struct LT(sbuf, r) b = {NULL, 0, 0};
      expr_text(F, &b, base, 0);
      diag_error(F->D, n->loc, LENDLE_D_RawDeref, 1, b.s, NULL);
    }
    switch (n->kind) {
    case LENDLE_N_DECL:
      for (uint32_t k = 0; k + 1 < n->list.n; k += 2) {
        int32_t v = ir_id(n->list, k), init = ir_id(n->list, k + 1);
        if (init < 0)
          continue;
        struct ann a = var_ann(F, v);
        lendle_loc l = ir_node(nodes, init)->loc ? ir_node(nodes, init)->loc : n->loc;
        if (ir_node(nodes, init)->kind == LENDLE_N_INITLIST)
          raw_init(F, &a, init, l, 0);
        else
          raw_convert(F, &a, init, l);
      }
      break;
    case LENDLE_N_COMPLIT:
      if (n->a >= 0 && ir_node(nodes, n->a)->kind == LENDLE_N_INITLIST) {
        struct ann a = type_ann(F, n->type);
        raw_init(F, &a, n->a, n->loc, 0);
      }
      break;
    case LENDLE_N_BINARY:
      if (n->op == LENDLE_B_ASSIGN) {
        struct ann a = decl_ann(F, n->a);
        raw_convert(F, &a, n->b, n->loc);
      }
      break;
    case LENDLE_N_ECAST: {
      struct ann ca = type_ann(F, n->type);
      if (ca.is_ptr && ca.kind != LENDLE_PK_NONE)
        raw_convert(F, &ca, n->a, n->loc);
      else
        slot_convert(F, &ca, n->a, n->loc);
      break;
    }
    case LENDLE_N_RETURN:
      if (n->a >= 0)
        raw_convert(F, &F->self->ret, n->a,
                    ir_node(nodes, n->a)->loc ? ir_node(nodes, n->a)->loc : n->loc);
      break;
    case LENDLE_N_CALL: {
      const struct LT(sig, r) *sg = n->sig >= 0 ? sigs_ref(F->sigs, n->sig) : NULL;
      for (uint32_t k = 0; k < n->list.n / 2; k++) {
        int32_t arg = ir_id(n->list, 2 * k);
        lendle_loc l = (lendle_loc)ir_id(n->list, 2 * k + 1);
        struct ann pa = {0};
        pa.lt = LT_NONE;
        pa.rec = -1;
        if (sg && k < sg->np)
          pa = anns_get(&sg->params, k);
        else
          pa.is_ptr = true; // (the `...`, or a call lendle has no signature for: lent)
        raw_convert(F, &pa, arg, l ? l : n->loc);
      }
      break;
    }
    default:
      break;
    }
  }
}

// ---------------------------------------------------------------------------
// Bounds (on unless --no-bounds or #pragma lendle no_bounds; docs/core.md,
// "Slice types and bounds"). Lendle can't tell how many elements a
// pointer points to, so outside a slice type's own functions
// (slice_impl), which are trusted for it, indexing and pointer arithmetic
// are errors, except an index or offset into an array of a known size
// that is a constant, or a counting loop's variable (the front end works
// out its range, LENDLE_F2_LOOP), in range. Subtracting two pointers
// reads no memory, so it is allowed. A slice type's pointer and length
// fields may be set only by its own functions, so its length stays the
// pointer's. Read off the expressions, so dead code is held to it too,
// as with raw pointers.

// The field lvalue e reads (through casts), or -1.
lifetimes(r) static int32_t field_read(const struct LT(fa, r) *F, int32_t e) {
  struct lendle_nodes nodes = F->nodes;
  for (int d = 0; e >= 0 && d < 64; d++) {
    const struct lendle_node *n = ir_node(nodes, e);
    if (n->kind == LENDLE_N_MEMBER)
      return n->field;
    if (n->kind == LENDLE_N_FULL || n->kind == LENDLE_N_ICAST ||
        (n->kind == LENDLE_N_ECAST && (n->op == LENDLE_C_NOOP || n->op == LENDLE_C_BITCAST))) {
      e = n->a;
      continue;
    }
    return -1;
  }
  return -1;
}

// Field f is a slice type's pointer (1) or length (2), else 0.
lifetimes(r) static int slice_field(const struct LT(fa, r) *F, int32_t f) {
  if (f < 0)
    return 0;
  const struct lendle_record *rec = ir_record(F->tu->records, ir_field(F->tu->fields, f)->rec);
  return rec->slice_ptr == f ? 1 : rec->slice_len == f ? 2 : 0;
}

// This function is one of record rec's own (slice_impl).
lifetimes(r) static bool impl_of(const struct LT(fa, r) *F, lendle_id rec) {
  for (uint32_t i = 0; i < F->fn->impls.n; i++)
    if (ir_id(F->fn->impls, i) == rec)
      return true;
  return false;
}

// "the length of slice type 'struct buf'", for messages.
lifetimes(r) static void slice_what(const struct LT(fa, r) *F, int32_t f, int which, char *buf,
                                    size_t n) {
  const char *name =
      ir_str(F->tu->strs, ir_record(F->tu->records, ir_field(F->tu->fields, f)->rec)->name);
  const char *part = which == 1 ? "pointer" : "length";
  if (name[0])
    snprintf(buf, n, "%s of slice type 'struct %s'", part, name);
  else
    snprintf(buf, n, "%s of a slice type", part);
}

lifetimes(r) static void bounds_error(struct LT(fa, r) *F, lendle_loc loc, int kind, int32_t e,
                                      const char *a1) {
  struct LT(sbuf, r) b = {NULL, 0, 0};
  expr_text(F, &b, e, 0);
  diag_error(F->D, loc, kind, a1 ? 2 : 1, b.s, a1);
}

// e reads a slice type's pointer field outside the type's own functions:
// indexing, offsetting or dereferencing it is an error (true if it was).
lifetimes(r) static bool slice_ptr_use(struct LT(fa, r) *F, int32_t e, lendle_loc loc) {
  int32_t f = field_read(F, e);
  if (slice_field(F, f) != 1 || impl_of(F, ir_field(F->tu->fields, f)->rec))
    return false;
  char what[160];
  slice_what(F, f, 1, what, sizeof what);
  bounds_error(F, loc, LENDLE_D_BoundsSlicePtr, e, what);
  return true;
}

// The number of elements of the array pointer value e decays from: N for
// T a[N] (a local, global, field, element or string literal), 0 for an
// array of no known size (a VLA, a flexible array member); -1 if e isn't
// a decayed array.
lifetimes(r) static int64_t decayed_count(const struct LT(fa, r) *F, int32_t e) {
  struct lendle_nodes nodes = F->nodes;
  while (e >= 0 &&
         (ir_node(nodes, e)->kind == LENDLE_N_FULL ||
          (ir_node(nodes, e)->kind == LENDLE_N_ICAST && ir_node(nodes, e)->op == LENDLE_C_NOOP)))
    e = ir_node(nodes, e)->a;
  if (e < 0 || ir_node(nodes, e)->kind != LENDLE_N_ICAST || ir_node(nodes, e)->op != LENDLE_C_DECAY)
    return -1;
  int32_t arr = ir_node(nodes, e)->a;
  if (arr < 0 || ir_node(nodes, arr)->type < 0)
    return 0;
  return (int64_t)ir_type(F->tu->types, ir_node(nodes, arr)->type)->count;
}

// p[k] or p + k (node i; k a constant if LENDLE_F2_KONST, a counting
// loop's variable between ilo and ival if LENDLE_F2_LOOP) with pointer p:
// allowed into an array of N with 0 <= k < N, and for k == 0 (p[0] is *p).
// The diagnostic it needs (0: none); report: emit it.
lifetimes(r) static int bounds_access(struct LT(fa, r) *F, int32_t i, int32_t p, bool index,
                                      bool report) {
  const struct lendle_node *n = ir_node(F->nodes, i);
  if (raw_source(F, p))
    return 0; // (a raw pointer: dereferencing it needs unsafe already)
  int32_t f = field_read(F, p);
  if (slice_field(F, f) == 1 && !impl_of(F, ir_field(F->tu->fields, f)->rec)) {
    if (report)
      slice_ptr_use(F, p, n->loc);
    return LENDLE_D_BoundsSlicePtr;
  }
  bool konst = (n->flags2 & LENDLE_F2_KONST) != 0;
  bool loop = (n->flags2 & LENDLE_F2_LOOP) != 0;
  int64_t count = decayed_count(F, p);
  int kind = 0;
  if (count > 0) {
    if (konst) {
      if (n->ival < 0 || n->ival >= count)
        kind = LENDLE_D_BoundsConst;
    } else if (loop) {
      if (n->ilo < 0 || n->ival >= count)
        kind = LENDLE_D_BoundsLoop;
    } else {
      kind = index ? LENDLE_D_BoundsArrayVar : LENDLE_D_BoundsArith;
    }
  } else if (!(konst && n->ival == 0 && count < 0)) {
    kind = index ? LENDLE_D_BoundsIndex : LENDLE_D_BoundsArith;
  }
  if (!kind || !report)
    return kind;
  struct LT(sbuf, r) b = {NULL, 0, 0};
  expr_text(F, &b, p, 0);
  char what[200];
  if (kind == LENDLE_D_BoundsArrayVar) {
    snprintf(what, sizeof what, "%lld element%s", (long long)count, count == 1 ? "" : "s");
    diag_error(F->D, n->loc, kind, 2, b.s, what);
  } else if (kind == LENDLE_D_BoundsConst) {
    char k[64];
    snprintf(k, sizeof k, "%s %lld", index ? "index" : "offset", (long long)n->ival);
    snprintf(what, sizeof what, "'%s' has %lld element%s", b.s, (long long)count,
             count == 1 ? "" : "s");
    diag_error(F->D, n->loc, kind, 2, k, what);
  } else if (kind == LENDLE_D_BoundsLoop) {
    char k[200];
    snprintf(k, sizeof k, "%s '%s'", index ? "index into" : "offset from", b.s);
    snprintf(what, sizeof what,
             "its loop takes the %s from %lld to %lld, and '%s' has %lld element%s",
             index ? "index" : "offset", (long long)n->ilo, (long long)n->ival, b.s,
             (long long)count, count == 1 ? "" : "s");
    diag_error(F->D, n->loc, kind, 2, k, what);
  } else {
    diag_error(F->D, n->loc, kind, 1, b.s, NULL);
  }
  return kind;
}

// Pointer value e is itself the result of arithmetic lendle reports (p + 1
// in p + 1 + n, or (p + 1)[i]): the outer step needs no error of its own.
lifetimes(r) static bool reported_arith(struct LT(fa, r) *F, int32_t e) {
  struct lendle_nodes nodes = F->nodes;
  for (int d = 0; e >= 0 && d < 64; d++) {
    const struct lendle_node *n = ir_node(nodes, e);
    if (n->kind == LENDLE_N_FULL || n->kind == LENDLE_N_ICAST ||
        (n->kind == LENDLE_N_ECAST && (n->op == LENDLE_C_NOOP || n->op == LENDLE_C_BITCAST))) {
      e = n->a;
      continue;
    }
    if (n->kind == LENDLE_N_BINARY && n->op == LENDLE_B_ADDITIVE && (n->flags & LENDLE_F_PTR) &&
        n->a >= 0 && n->b >= 0)
      return bounds_access(F, e, (ir_node(nodes, n->a)->flags & LENDLE_F_PTR) ? n->a : n->b, false,
                           false) != 0;
    if (((n->kind == LENDLE_N_UNARY && n->op == LENDLE_U_INCDEC) ||
         (n->kind == LENDLE_N_BINARY && n->op == LENDLE_B_COMPOUND)) && n->a >= 0 &&
        (ir_node(nodes, n->a)->flags & LENDLE_F_PTR))
      return !raw_lval(F, n->a) && !((n->flags2 & LENDLE_F2_KONST) && n->ival == 0);
    return false;
  }
  return false;
}

// lvalue e (an assignment's left side, ++/--, &e) is a slice type's
// pointer or length field, set outside the type's own functions.
// (offset: e += k, e++ on the pointer: reported as offsetting it)
lifetimes(r) static bool slice_field_write(struct LT(fa, r) *F, int32_t e, lendle_loc loc,
                                           bool offset) {
  int32_t f = field_read(F, e);
  int which = slice_field(F, f);
  if (!which || impl_of(F, ir_field(F->tu->fields, f)->rec))
    return false;
  if (which == 1 && offset)
    return slice_ptr_use(F, e, loc);
  char what[160];
  slice_what(F, f, which, what, sizeof what);
  bounds_error(F, loc, LENDLE_D_SliceField, e, what);
  return true;
}

// An initializer that leaves a field zero (NULL, 0, or none given).
lifetimes(r) static bool zero_init(const struct LT(fa, r) *F, int32_t e) {
  struct lendle_nodes nodes = F->nodes;
  while (e >= 0 &&
         (ir_node(nodes, e)->kind == LENDLE_N_ICAST || ir_node(nodes, e)->kind == LENDLE_N_FULL))
    e = ir_node(nodes, e)->a;
  if (e < 0)
    return true;
  const struct lendle_node *n = ir_node(nodes, e);
  return n->kind == LENDLE_N_IMPLICIT || (n->flags & LENDLE_F_NPC) ||
         ((n->flags & LENDLE_F_ICONST) && n->ival == 0);
}

// An initializer list for a value of this type (C order, as init_list
// reads it): giving a slice type's pointer or length a value is setting
// it (an empty slice, {0} or {NULL, 0}, is fine).
lifetimes(r) static void slice_init(struct LT(fa, r) *F, lendle_id type, int32_t il, lendle_loc loc,
                                    int depth) {
  const struct lendle_tu *tu = F->tu;
  struct lendle_nodes nodes = F->nodes;
  if (type < 0 || depth > 64)
    return;
  const struct lendle_type *t = ir_type(tu->types, type);
  struct lendle_list inits = ir_node(nodes, il)->list;
  if (t->is_array) {
    for (uint32_t i = 0; i < inits.n; i++)
      if (ir_node(nodes, ir_id(inits, i))->kind == LENDLE_N_INITLIST)
        slice_init(F, t->pointee, ir_id(inits, i), loc, depth + 1);
    return;
  }
  if (t->is_ptr || t->rec < 0)
    return;
  const struct lendle_record *rec = ir_record(tu->records, t->rec);
  if (!rec->has_def || rec->is_union)
    return;
  for (uint32_t k = 0, i = 0; k < rec->fields.n && i < inits.n; k++) {
    int32_t init = ir_id(inits, i++);
    lendle_id f = ir_id(rec->fields, k);
    lendle_loc l = ir_node(nodes, init)->loc ? ir_node(nodes, init)->loc : loc;
    if (ir_node(nodes, init)->kind == LENDLE_N_INITLIST) {
      slice_init(F, ir_field(tu->fields, f)->type, init, l, depth + 1);
      continue;
    }
    int which = slice_field(F, f);
    if (!which || impl_of(F, t->rec) || zero_init(F, init))
      continue;
    char what[160];
    slice_what(F, f, which, what, sizeof what);
    diag_error(F->D, l, LENDLE_D_SliceField, 2, ir_str(tu->strs, ir_field(tu->fields, f)->name),
               what);
  }
}

lifetimes(r) static void check_bounds(struct LT(fa, r) *F) {
  const struct lendle_fn *fn = F->fn;
  struct lendle_nodes nodes = F->nodes;
  if (!fn->bounds)
    return;
  // a slice type's own functions are trusted for indexing and arithmetic
  bool trusted = fn->impls.n > 0;
  for (uint32_t i = 0; i < fn->nodes.n; i++) {
    const struct lendle_node *n = ir_node(nodes, i);
    if (n->flags2 & LENDLE_F2_SYSMACRO)
      continue; // (a system header's macro: trusted, as its functions are)
    switch (n->kind) {
    case LENDLE_N_INDEX:
      if (!trusted && n->a >= 0 && !reported_arith(F, n->a))
        bounds_access(F, (int32_t)i, n->a, true, true);
      break;
    case LENDLE_N_MEMBER:
      if (n->op && !trusted && n->a >= 0 && !raw_source(F, n->a))
        slice_ptr_use(F, n->a, n->loc);
      break;
    case LENDLE_N_UNARY:
      if (n->a < 0)
        break;
      if (n->op == LENDLE_U_DEREF && !trusted && !raw_source(F, n->a)) {
        slice_ptr_use(F, n->a, n->loc);
      } else if (n->op == LENDLE_U_INCDEC) {
        if (slice_field_write(F, n->a, n->loc, true))
          break;
        if (!trusted && (ir_node(nodes, n->a)->flags & LENDLE_F_PTR) && !raw_lval(F, n->a))
          bounds_error(F, n->loc, LENDLE_D_BoundsArith, n->a, NULL);
      } else if (n->op == LENDLE_U_ADDR) {
        slice_field_write(F, n->a, n->loc, false);
      }
      break;
    case LENDLE_N_BINARY:
      if (n->a < 0 || n->b < 0)
        break;
      if (n->op == LENDLE_B_ADDITIVE && !trusted) {
        bool pa = (ir_node(nodes, n->a)->flags & LENDLE_F_PTR) != 0,
             pb = (ir_node(nodes, n->b)->flags & LENDLE_F_PTR) != 0;
        int32_t p = pa ? n->a : n->b;
        // p + k, k + p, p - k (p - q, two pointers, reads no memory)
        if ((n->flags & LENDLE_F_PTR) && !(pa && pb) && !reported_arith(F, p))
          bounds_access(F, (int32_t)i, p, false, true);
      } else if (n->op == LENDLE_B_ASSIGN || n->op == LENDLE_B_COMPOUND) {
        bool step = n->op == LENDLE_B_COMPOUND && (ir_node(nodes, n->a)->flags & LENDLE_F_PTR);
        if (slice_field_write(F, n->a, n->loc, step))
          break;
        if (step && !trusted && !raw_lval(F, n->a) &&
            !((n->flags2 & LENDLE_F2_KONST) && n->ival == 0))
          bounds_error(F, n->loc, LENDLE_D_BoundsArith, n->a, NULL);
      }
      break;
    case LENDLE_N_DECL:
      for (uint32_t k = 0; k + 1 < n->list.n; k += 2) {
        int32_t v = ir_id(n->list, k), init = ir_id(n->list, k + 1);
        if (init >= 0 && ir_node(nodes, init)->kind == LENDLE_N_INITLIST)
          slice_init(F, ir_var(F->vars, v)->type, init,
                     ir_node(nodes, init)->loc ? ir_node(nodes, init)->loc : n->loc, 0);
      }
      break;
    case LENDLE_N_COMPLIT:
      if (n->a >= 0 && ir_node(nodes, n->a)->kind == LENDLE_N_INITLIST)
        slice_init(F, n->type, n->a, n->loc, 0);
      break;
    default:
      break;
    }
  }
}

// Each variable's annotation with the defaults applied. An unannotated
// pointer parameter takes the signature's (a borrow, see build_sig). An
// unannotated pointer local is own if it is initialized or assigned from
// a call that returns own (`char *p = malloc(n)`), and otherwise a borrow,
// whose loans come from its initializer and later assignments like every
// local's: shared if it points to const or is given a shared borrow,
// mutable otherwise.
lifetimes(r) static void infer_readonly(struct LT(fa, r) *F, struct LT(bools, r) *inferred);

lifetimes(r) static void infer_vars(struct LT(fa, r) *F) {
  const struct lendle_fn *fn = F->fn;
  struct lendle_vars vars = F->vars;
  struct lendle_nodes nodes = F->nodes;
  struct LT(bools, r) owned = bools_znew(F->A, fn->vars.n + 1);
  for (uint32_t i = 0; i < fn->nodes.n; i++) {
    const struct lendle_node *n = ir_node(nodes, i);
    if (n->kind == LENDLE_N_DECL) {
      for (uint32_t k = 0; k + 1 < n->list.n; k += 2)
        if (owned_source(F, ir_id(n->list, k + 1)))
          *bools_at(&owned, ir_id(n->list, k)) = true;
    } else if (n->kind == LENDLE_N_BINARY && n->op == LENDLE_B_ASSIGN &&
               ir_node(nodes, n->a)->kind == LENDLE_N_VAR && ir_node(nodes, n->a)->var >= 0) {
      if (owned_source(F, n->b))
        *bools_at(&owned, ir_node(nodes, n->a)->var) = true;
    } else if (n->kind == LENDLE_N_CALL && n->sig >= 0) {
      // getline(&line, ...): line holds what the callee allocates
      const struct LT(sig, r) *sg = sigs_ref(F->sigs, n->sig);
      for (uint32_t k = 0; k < n->list.n / 2 && k < sg->np; k++) {
        if (!anns_ref(&sg->params, k)->is_ptr ||
            anns_ref(&sg->params, k)->inner_kind != LENDLE_PK_OWN)
          continue;
        int32_t e = ir_id(n->list, 2 * k);
        while (e >= 0 && (ir_node(nodes, e)->kind == LENDLE_N_ICAST ||
                          ir_node(nodes, e)->kind == LENDLE_N_ECAST ||
                          ir_node(nodes, e)->kind == LENDLE_N_FULL))
          e = ir_node(nodes, e)->a;
        if (e >= 0 && ir_node(nodes, e)->kind == LENDLE_N_UNARY &&
            ir_node(nodes, e)->op == LENDLE_U_ADDR &&
            ir_node(nodes, ir_node(nodes, e)->a)->kind == LENDLE_N_VAR &&
            ir_node(nodes, ir_node(nodes, e)->a)->var >= 0)
          *bools_at(&owned, ir_node(nodes, ir_node(nodes, e)->a)->var) = true;
      }
    }
  }
  struct LT(bools, r) inferred = bools_znew(F->A, fn->vars.n + 1);
  struct LT(bools, r) dflt = bools_znew(F->A, fn->vars.n + 1);
  for (uint32_t v = 0; v < fn->vars.n; v++) {
    struct ann a = ann_of(F->T, ir_var(vars, v)->type);
    lendle_id pi = ir_var(vars, v)->param;
    if (pi >= 0 && (uint32_t)pi < F->self->np && ir_var(vars, v)->local) {
      // a parameter is what the function's contract says, defaults and
      // allocator attributes applied: the same object calls are checked
      // against (docs/core.md)
      a = anns_get(&F->self->params, pi);
    } else if (a.is_ptr && a.kind == LENDLE_PK_NONE && !a.fn_ptr && ir_var(vars, v)->local) {
      if (pi >= 0) {
      } else if (bools_get(&owned, v) && !a.is_array) {
        a.kind = LENDLE_PK_OWN;
      } else {
        a.kind = a.pointee_const ? LENDLE_PK_REF : LENDLE_PK_MUT;
        a.lt = F->T->s_under;
        *bools_at(&inferred, v) = a.kind == LENDLE_PK_MUT;
        *bools_at(&dflt, v) = !a.is_array;
      }
    }
    *anns_at(&F->vann, v) = a;
  }
  // A local given a raw pointer is raw (Rust's `let p = n.prev;`), which
  // can make more locals raw: repeat until nothing changes.
  for (bool more = true; more;) {
    more = false;
    for (uint32_t i = 0; i < fn->nodes.n; i++) {
      const struct lendle_node *n = ir_node(nodes, i);
      int32_t v = -1, src = -1;
      for (uint32_t k = 0; n->kind == LENDLE_N_DECL && k + 1 < n->list.n; k += 2) {
        int32_t w = ir_id(n->list, k), init = ir_id(n->list, k + 1);
        if (bools_get(&dflt, w) && anns_ref(&F->vann, w)->kind != LENDLE_PK_RAW && init >= 0 &&
            raw_source(F, init)) {
          v = w;
          break;
        }
      }
      if (n->kind == LENDLE_N_BINARY && n->op == LENDLE_B_ASSIGN &&
          ir_node(nodes, n->a)->kind == LENDLE_N_VAR && ir_node(nodes, n->a)->var >= 0) {
        int32_t w = ir_node(nodes, n->a)->var;
        src = n->b;
        if (bools_get(&dflt, w) && anns_ref(&F->vann, w)->kind != LENDLE_PK_RAW &&
            raw_source(F, src))
          v = w;
      }
      if (v < 0)
        continue;
      anns_at(&F->vann, v)->kind = LENDLE_PK_RAW;
      anns_at(&F->vann, v)->lt = LT_NONE;
      *bools_at(&inferred, v) = false;
      more = true;
    }
  }
  // Mutable borrows given a shared one become shared; that can make more
  // locals shared, so repeat until nothing changes.
  bool changed = true;
  while (changed) {
    changed = false;
    for (uint32_t i = 0; i < fn->nodes.n; i++) {
      const struct lendle_node *n = ir_node(nodes, i);
      if (n->kind == LENDLE_N_DECL) {
        for (uint32_t k = 0; k + 1 < n->list.n; k += 2) {
          int32_t v = ir_id(n->list, k);
          if (bools_get(&inferred, v) && shared_source(F, ir_id(n->list, k + 1))) {
            anns_at(&F->vann, v)->kind = LENDLE_PK_REF;
            *bools_at(&inferred, v) = false;
            changed = true;
          }
        }
      } else if (n->kind == LENDLE_N_BINARY && n->op == LENDLE_B_ASSIGN &&
                 ir_node(nodes, n->a)->kind == LENDLE_N_VAR && ir_node(nodes, n->a)->var >= 0) {
        int32_t v = ir_node(nodes, n->a)->var;
        if (bools_get(&inferred, v) && shared_source(F, n->b)) {
          anns_at(&F->vann, v)->kind = LENDLE_PK_REF;
          *bools_at(&inferred, v) = false;
          changed = true;
        }
      } else if (n->kind == LENDLE_N_CALL && n->sig >= 0 && n->list.n >= 4 &&
                 sigs_ref(F->sigs, n->sig)->builtin == B_STRTOL &&
                 shared_source(F, ir_id(n->list, 0))) {
        // strtol(s, &end, 10): end points into s
        int32_t e = ir_id(n->list, 2);
        while (e >= 0 && (ir_node(nodes, e)->kind == LENDLE_N_ICAST ||
                          ir_node(nodes, e)->kind == LENDLE_N_ECAST))
          e = ir_node(nodes, e)->a;
        if (e >= 0 && ir_node(nodes, e)->kind == LENDLE_N_UNARY &&
            ir_node(nodes, e)->op == LENDLE_U_ADDR &&
            ir_node(nodes, ir_node(nodes, e)->a)->kind == LENDLE_N_VAR) {
          int32_t v = ir_node(nodes, ir_node(nodes, e)->a)->var;
          if (v >= 0 && bools_get(&inferred, v)) {
            anns_at(&F->vann, v)->kind = LENDLE_PK_REF;
            *bools_at(&inferred, v) = false;
            changed = true;
          }
        }
      }
    }
  }
  infer_readonly(F, &inferred);
}

// Every variable read in the expression tree of e (calls excluded: their
// arguments are uses of their own) is marked in mu.
lifetimes(r) static bool mark_vars(const struct LT(fa, r) *F, int32_t e, struct LT(bools, r) *mu) {
  bool news = false;
  if (e < 0)
    return news;
  struct LT(ivec, r) stk = {NULL, 0, 0};
  ivec_push(F->A, &stk, e);
  while (stk.n) {
    int32_t x = ivec_pop(&stk);
    const struct lendle_node *n = ir_node(F->nodes, x);
    if (n->kind == LENDLE_N_VAR && n->var >= 0 && !bools_get(mu, n->var)) {
      *bools_at(mu, n->var) = true;
      news = true;
    }
    if (n->kind == LENDLE_N_CALL)
      continue;
    push_children(F, &stk, x);
  }
  return news;
}

// A pointer local declared to point to non-const data, given nothing
// shared, is a mutable borrow by its type; but if nothing is ever written
// through it, it is only read through and a shared borrow says what it
// does (Rust's `let p = &buf[..]`): `char *sp = s; while (*sp == ' ') sp++;`
// (byte-buffer and string cursors are often `unsigned char *` throughout).
// A use that may write through it, or lend it on mutably, keeps it
// mutable: an assignment or ++/-- through it, an argument for a parameter
// that isn't a shared borrow (variadic ones too), a store into memory,
// &p, an own or mutable return, a copy into a local that is itself used
// so. Everything else (reads through it, comparisons, arithmetic, NULL
// tests) is a read.
lifetimes(r) static void infer_readonly(struct LT(fa, r) *F, struct LT(bools, r) *inferred) {
  const struct lendle_fn *fn = F->fn;
  struct lendle_nodes nodes = F->nodes;
  uint32_t nv = fn->vars.n;
  bool any = false;
  for (uint32_t v = 0; v < nv; v++)
    any |= bools_get(inferred, v);
  if (!any)
    return;
  struct LT(bools, r) mu = bools_znew(F->A, nv + 1);
  // &p given to a parameter `T *ref(a) *` (an out-parameter that hands
  // back a shared borrow): the callee may store a shared borrow in p and
  // read through it, never write through it, so p may stay shared. naddr
  // counts each variable's &v, nshared those of this kind.
  struct LT(bools, r) shared_addr = bools_znew(F->A, fn->nodes.n + 1);
  struct LT(u32s, r) naddr = u32s_znew(F->A, nv + 1);
  struct LT(u32s, r) nshared = u32s_znew(F->A, nv + 1);
  for (uint32_t i = 0; i < fn->nodes.n; i++) {
    const struct lendle_node *n = ir_node(nodes, i);
    if (n->kind == LENDLE_N_UNARY && n->op == LENDLE_U_ADDR &&
        ir_node(nodes, n->a)->kind == LENDLE_N_VAR && ir_node(nodes, n->a)->var >= 0)
      (*u32s_at(&naddr, ir_node(nodes, n->a)->var))++;
    if (n->kind != LENDLE_N_CALL || n->sig < 0)
      continue;
    const struct LT(sig, r) *sg = sigs_ref(F->sigs, n->sig);
    for (uint32_t k = 0; 2 * k < n->list.n && k < sg->np; k++) {
      int32_t e = ir_id(n->list, 2 * k);
      const struct ann *pa = anns_ref(&sg->params, k);
      if (e < 0 || !pa->is_ptr || pa->fn_ptr || pa->inner_kind != LENDLE_PK_REF)
        continue;
      const struct lendle_node *x = ir_node(nodes, e);
      if (x->kind == LENDLE_N_UNARY && x->op == LENDLE_U_ADDR &&
          ir_node(nodes, x->a)->kind == LENDLE_N_VAR && ir_node(nodes, x->a)->var >= 0 &&
          !bools_get(&shared_addr, e)) {
        *bools_at(&shared_addr, e) = true;
        (*u32s_at(&nshared, ir_node(nodes, x->a)->var))++;
      }
    }
  }
  // copies: src[i] flows into dst[i]'s variable (a local pointer)
  struct LT(ivec, r) cdst = {NULL, 0, 0}, csrc = {NULL, 0, 0};
  for (uint32_t i = 0; i < fn->nodes.n; i++) {
    const struct lendle_node *n = ir_node(nodes, i);
    switch (n->kind) {
    case LENDLE_N_DECL:
      for (uint32_t k = 0; k + 1 < n->list.n; k += 2) {
        int32_t v = ir_id(n->list, k), e = ir_id(n->list, k + 1);
        if (v < 0 || e < 0)
          continue;
        if (anns_ref(&F->vann, v)->is_ptr && !anns_ref(&F->vann, v)->is_array) {
          ivec_push(F->A, &cdst, v);
          ivec_push(F->A, &csrc, e);
        }
      }
      break;
    case LENDLE_N_BINARY:
      if (n->op != LENDLE_B_ASSIGN && n->op != LENDLE_B_COMPOUND)
        break;
      if (n->op == LENDLE_B_ASSIGN && ir_node(nodes, n->a)->kind == LENDLE_N_VAR &&
          ir_node(nodes, n->a)->var >= 0 && ir_var(F->vars, ir_node(nodes, n->a)->var)->local) {
        int32_t w = ir_node(nodes, n->a)->var;
        if (anns_ref(&F->vann, w)->is_ptr && !anns_ref(&F->vann, w)->is_array) {
          ivec_push(F->A, &cdst, w);
          ivec_push(F->A, &csrc, n->b);
        }
        break;
      }
      if (ir_node(nodes, n->a)->kind == LENDLE_N_VAR)
        break; // p += n, or an integer
      mark_vars(F, n->a, &mu); // a write through what the left side reaches
      mark_vars(F, n->b, &mu); // a pointer stored in memory
      break;
    case LENDLE_N_UNARY:
      if (n->op == LENDLE_U_INCDEC && ir_node(nodes, n->a)->kind != LENDLE_N_VAR)
        mark_vars(F, n->a, &mu);
      else if (n->op == LENDLE_U_ADDR && ir_node(nodes, n->a)->kind == LENDLE_N_VAR &&
               !bools_get(&shared_addr, i))
        mark_vars(F, n->a, &mu); // &p (unless given to a T *ref(a) * parameter: above)
      break;
    case LENDLE_N_CALL: {
      const struct LT(sig, r) *sg = n->sig >= 0 ? sigs_ref(F->sigs, n->sig) : NULL;
      for (uint32_t k = 0; 2 * k < n->list.n; k++) {
        int32_t e = ir_id(n->list, 2 * k);
        if (e < 0)
          continue;
        const struct ann *pa = sg && k < sg->np ? anns_ref(&sg->params, k) : NULL;
        if (pa && !pa->is_ptr && !pa->fn_ptr)
          continue;
        if (pa && pa->is_ptr && !pa->fn_ptr &&
            (pa->kind == LENDLE_PK_REF || (pa->kind == LENDLE_PK_NONE && pa->pointee_const)))
          continue;
        if (bools_get(&shared_addr, e))
          continue;
        // a value with no pointer in it (printf("%c", *p)) lends nothing
        lendle_id ty = ir_node(nodes, e)->type;
        if (!pa && ty >= 0 && !ir_type(F->tu->types, ty)->is_ptr &&
            !ir_type(F->tu->types, ty)->is_array && ir_type(F->tu->types, ty)->rec < 0)
          continue;
        mark_vars(F, e, &mu);
      }
      break;
    }
    case LENDLE_N_RETURN:
      if (n->a >= 0 && !(F->self->ret.is_ptr && F->self->ret.kind == LENDLE_PK_REF))
        mark_vars(F, n->a, &mu);
      break;
    case LENDLE_N_INITLIST:
    case LENDLE_N_COMPLIT:
    case LENDLE_N_OTHER:
      mark_vars(F, (int32_t)i, &mu);
      break;
    default:
      break;
    }
  }
  // a copy into a local that isn't an inferred one: one that may be
  // written through (a mutable or owned local, a parameter) makes the
  // source mutable; then follow copies into used locals to a fixpoint
  for (uint32_t c = 0; c < cdst.n; c++) {
    int32_t w = ivec_get(&cdst, c);
    if (!bools_get(inferred, w) &&
        !(anns_ref(&F->vann, w)->is_ptr && anns_ref(&F->vann, w)->kind == LENDLE_PK_REF))
      mark_vars(F, ivec_get(&csrc, c), &mu);
  }
  bool changed = true;
  while (changed) {
    changed = false;
    for (uint32_t c = 0; c < cdst.n; c++) {
      int32_t w = ivec_get(&cdst, c);
      if (!bools_get(inferred, w) || !bools_get(&mu, w))
        continue;
      if (mark_vars(F, ivec_get(&csrc, c), &mu))
        changed = true;
    }
  }
  for (uint32_t v = 0; v < nv; v++)
    if (bools_get(inferred, v) && !bools_get(&mu, v) &&
        (!ir_var(F->vars, v)->addr_taken ||
         (u32s_get(&naddr, v) > 0 && u32s_get(&naddr, v) == u32s_get(&nshared, v)))) {
      anns_at(&F->vann, v)->kind = LENDLE_PK_REF;
      *bools_at(inferred, v) = false;
    }
}

// call_parent/call_arg: for each call, the call whose argument it is part of
// (the innermost), as f(g(x), h(y)) makes h's call inside f's argument 1.
lifetimes(r) static void compute_call_parents(struct LT(fa, r) *F) {
  const struct lendle_fn *fn = F->fn;
  struct lendle_nodes nodes = F->nodes;
  F->call_parent = i32s_new(F->A, fn->nodes.n + 1);
  i32s_fill(&F->call_parent, 0xff);
  F->call_arg = u32s_znew(F->A, fn->nodes.n + 1);
  struct LT(ivec, r) stk = {NULL, 0, 0};
  for (uint32_t c = 0; c < fn->nodes.n; c++) {
    if (ir_node(nodes, c)->kind != LENDLE_N_CALL)
      continue;
    for (uint32_t k = 0; 2 * k < ir_node(nodes, c)->list.n; k++) {
      ivec_clear(&stk);
      if (ir_id(ir_node(nodes, c)->list, 2 * k) >= 0)
        ivec_push(F->A, &stk, ir_id(ir_node(nodes, c)->list, 2 * k));
      while (stk.n) {
        int32_t x = ivec_pop(&stk);
        if (ir_node(nodes, x)->kind == LENDLE_N_CALL) {
          *i32s_at(&F->call_parent, x) = (int32_t)c;
          *u32s_at(&F->call_arg, x) = k;
          continue; // what's inside it belongs to it
        }
        push_children(F, &stk, x);
      }
    }
  }
}

// Where each call's result goes, for calls whose owned result an
// out-parameter borrows from (ref(return)): assigned (RD_ASSIGN), a
// declaration's initializer (RD_DECL) or returned (RD_RETURN); 0
// anywhere else, which lendle can't follow (ResultNotStored).
enum { RD_NONE, RD_ASSIGN, RD_DECL, RD_RETURN };
lifetimes(r) static int32_t strip_value(const struct LT(fa, r) *F, int32_t e) {
  struct lendle_nodes nodes = F->nodes;
  while (e >= 0 &&
         (ir_node(nodes, e)->kind == LENDLE_N_FULL ||
          (ir_node(nodes, e)->kind == LENDLE_N_ICAST && ir_node(nodes, e)->op != LENDLE_C_LTOR)))
    e = ir_node(nodes, e)->a;
  return e >= 0 && ir_node(nodes, e)->kind == LENDLE_N_CALL ? e : -1;
}
lifetimes(r) static void compute_res_dest(struct LT(fa, r) *F) {
  const struct lendle_fn *fn = F->fn;
  struct lendle_nodes nodes = F->nodes;
  F->res_dest = u8s_znew(F->A, fn->nodes.n + 1);
  for (uint32_t i = 0; i < fn->nodes.n; i++) {
    const struct lendle_node *n = ir_node(nodes, i);
    int32_t c = -1;
    uint8_t k = RD_NONE;
    if (n->kind == LENDLE_N_BINARY && n->op == LENDLE_B_ASSIGN) {
      c = strip_value(F, n->b);
      k = RD_ASSIGN;
    } else if (n->kind == LENDLE_N_RETURN) {
      c = strip_value(F, n->a);
      k = RD_RETURN;
    } else if (n->kind == LENDLE_N_DECL) {
      for (uint32_t j = 0; j + 1 < n->list.n; j += 2) {
        int32_t d = strip_value(F, ir_id(n->list, j + 1));
        if (d >= 0)
          *u8s_at(&F->res_dest, d) = RD_DECL;
      }
    }
    if (c >= 0)
      *u8s_at(&F->res_dest, c) = k;
  }
}

lifetimes(r) void analyze_fn(const struct arena *A, const struct LT(tuctx, r) *T,
                             struct diags *D, const struct lendle_fn *ref(r) fn) {
  size_t mark = arena_mark(A);
  struct LT(fa, r) F;
  memset(&F, 0, sizeof F);
  F.A = A;
  F.T = T;
  F.tu = T->tu;
  F.fn = fn;
  F.nodes = fn->nodes;
  F.blocks = fn->blocks;
  F.vars = fn->vars;
  F.sigs = &T->sigs;
  F.self = sigs_ref(&T->sigs, fn->sig);
  F.D = D;
  F.cur_block = -1;
  F.def_cur = -1;
  F.vann = anns_new(A, fn->vars.n + 1);
  infer_vars(&F);
  check_raw(&F);
  check_bounds(&F);
  // a pointer variable whose type lendle can't read (fail closed)
  for (uint32_t v = 0; v < fn->vars.n; v++) {
    lendle_id t = ir_var(fn->vars, v)->type;
    if (t >= 0 && ir_type(T->tu->types, t)->unknown)
      diag_error(F.D, ir_var(fn->vars, v)->loc, LENDLE_D_UntrackedType, 2,
                 ir_str(T->tu->strs, ir_var(fn->vars, v)->name), "a spelling it doesn't know");
    if (t >= 0 && ir_type(T->tu->types, t)->raw_mixed && ir_var(fn->vars, v)->param < 0)
      diag_error(F.D, ir_var(fn->vars, v)->loc, LENDLE_D_RawMixed, 2,
                 ir_str(T->tu->strs, ir_var(fn->vars, v)->name), "another annotation");
  }

  // root places: one per variable, with the variable's id
  places_reserve(A, &F.places, fn->vars.n + 64);
  for (uint32_t v = 0; v < fn->vars.n; v++) {
    struct place p = {-1,      (int32_t)v, -1,      ir_var(fn->vars, v)->type,
                      -1,      0,          PK_ROOT, false,
                      false,   false,      false,   false,
                      PK_ROOT, false};
    places_push(A, &F.places, p);
  }
  F.region_of = i32s_new(A, fn->nodes.n + 1);
  i32s_fill(&F.region_of, 0xff);
  F.vals = absvals_new(A, fn->nodes.n + 1);
  F.has_val = u8s_znew(A, fn->nodes.n + 1);
  F.deref_loans = u8s_znew(A, fn->vars.n + 1);
  F.holders = ivecs_znew(A, fn->vars.n + 1);
  F.holders_all = u8s_znew(A, fn->vars.n + 1);
  F.rec_owns = u8s_znew(A, T->tu->records.n + 1);
  F.rec_region = u8s_znew(A, T->tu->records.n + 1);
  F.rec_stamp = u32s_znew(A, T->tu->records.n + 1);
  for (uint32_t i = 0; i < F.self->np; i++)
    if (ann_borrow(anns_ref(&F.self->params, i)) && i32s_get(&F.self->plt, i) != T->s_static &&
        i32s_get(&F.self->plt, i) != T->s_region &&
        reaches_region(&F, anns_ref(&F.self->params, i)))
      ivec_push(A, &F.r_out, i32s_get(&F.self->plt, i));
  F.nwords = (fn->vars.n + 63) / 64 + 1;
  F.cur = u64s_znew(A, F.nwords);
  F.block_stamp = u32s_znew(A, fn->blocks.n + 1);
  F.var_stamp = u32s_znew(A, fn->vars.n + 1);
  F.site_of = u8s_znew(A, fn->nodes.n + 1);
  F.stvar = u8s_znew(A, fn->vars.n + 1);
  F.repointed = u8s_znew(A, fn->vars.n + 1);
  F.flag_rel = u8s_znew(A, fn->vars.n + 1);
  F.flag_k = i64s_znew(A, fn->vars.n + 1);
  F.flag_node = u8s_znew(A, fn->nodes.n + 1);
  F.site_node = i32s_znew(A, 256);
  if (F.self->status) {
    F.self_site = ++F.nsites;
    *i32s_at(&F.site_node, F.self_site) = -1;
  }
  F.ret_out = i32s_znew(A, fn->blocks.n + 1);
  F.escaped = u8s_znew(A, fn->vars.n + 1);
  F.wr_rec = u32s_znew(A, T->tu->records.n + 1);
  F.wr_slot = u32s_znew(A, T->tu->records.n + 1);
  F.wr_seen = u32s_znew(A, 2 * T->tu->types.n + 1);

  find_status_vars(&F);
  find_repointed(&F);
  find_array_ptrs(&F);
  find_escaped(&F);
  double t0 = prof_now();
  compute_use_def(&F);
  compute_call_parents(&F);
  compute_res_dest(&F);
  for (uint32_t i = 0; i < F.self->np && i < fn->params.n; i++)
    if (bools_get(&F.self->retout, i))
      ivec_push(A, &F.retout, ir_id(fn->params, i));
  compute_rpo(&F);
  compute_liveness(&F);
  if (T->profile)
    prof_add(P_LIVE, prof_now() - t0);
  dataflow(&F);
  arena_release(A, mark);
}
