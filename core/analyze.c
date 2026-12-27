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

// The core indexes the IR's arrays (nodes[i], vars[v], ...) everywhere, with
// lengths that come with the IR rather than as slice types: bounds aren't
// checked in this file (README, "Self-check").
#pragma lendle no_bounds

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

struct loan {
  int32_t place;  // borrowed place, -1 for parameter and region loans
  int32_t region; // region loan: the region, else -1
  int32_t param;  // parameter loan: the parameter's variable, else -1
  lendle_id lt;       // parameter loan: its lifetime
  lendle_loc loc;
  bool mut;
};

struct lkey {
  int32_t tag, a, b, c;
};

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

struct lifetimes(r) ownvec {
  struct ownent *mut(r) v;
  uint32_t n, cap;
};

// variable -> set (loans or region tags), sorted by variable
struct lifetimes(r) vent {
  int32_t var;
  const struct iset *ref(r) s;
};

struct lifetimes(r) vmap {
  struct LT(vent, r) *mut(r) v;
  uint32_t n, cap;
};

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
  const struct lendle_node *ref(r) nodes;
  const struct lendle_block *ref(r) blocks;
  const struct lendle_var *ref(r) vars;
  const struct LT(sig, r) *ref(r) sigs;
  const struct LT(sig, r) *ref(r) self;
  struct diags *mut(r) D;
  struct ann *mut(r) vann; // by var: its annotation, defaults applied

  struct place *mut(r) places;
  uint32_t nplaces, cplaces;
  int32_t *mut(r) phash; // place ids, -1 = empty
  uint32_t phcap;
  struct LT(ivec, r) ord_place; // ord -> place

  struct loan *mut(r) loans;
  struct lkey *mut(r) lkeys;
  int32_t *mut(r) lroot; // by loan: the variable its place derefs through, else -1
  uint32_t nloans, cloans;
  int32_t *mut(r) lhash;
  uint32_t lhcap;

  int32_t *mut(r) region_of; // by node
  struct LT(ivec, r) region_locs;

  uint8_t *mut(r) deref_loans; // by var: a loan's place derefs through it
  // by var v: the variables whose loan sets may hold a loan through v (so
  // reassigning v only revisits those), or all of them (holders_all)
  struct LT(ivec, r) *mut(r) holders;
  uint8_t *mut(r) holders_all;
  uint8_t *mut(r) rec_owns;    // by record: 0 not known yet, 1 no owned fields, 2 some

  struct LT(absval, r) *mut(r) vals; // by node
  uint8_t *mut(r) has_val;
  // by node: its value is a raw pointer however it is computed
  // (raw_source: through casts, arithmetic, an integer), so it carries no
  // loan and names no place to alias (h80, k12, b16); NULL if none is
  uint8_t *mut(r) rawn;
  bool any_via; // some ownent.via was set (put_back_taken)
  // by call node: the call it is an argument of (innermost), and which
  // argument, else -1
  int32_t *mut(r) call_parent;
  uint32_t *mut(r) call_arg;
  // loans held by argument values of the calls being made (not in any
  // variable, but alive until the call they are passed to returns)
  const struct iset *ref(r) held;
  const struct iset *ref(r) held_own; // ...by the call's own arguments: they
                                      // only stop moves (borrows are checked
                                      // against the other arguments in call)
  lendle_loc held_loc;
  const struct iset *ref(r) access_except; // loans access() doesn't check against
  bool moving_fresh; // the move being made returns fresh memory (sig->ret_mem)
  bool lend_uninit; // the borrow being made is for a T *uninit parameter: its
                    // owned fields may be moved out (it fills them in)

  // liveness
  uint32_t nwords;
  uint64_t *mut(r) live_in;  // by block, nwords each
  uint64_t *mut(r) live_out;
  uint32_t *mut(r) estart;   // first element of each block
  int32_t *mut(r) gen_var;   // by element
  int32_t *mut(r) gen_node;
  int32_t *mut(r) def_var;
  struct LT(ivec, r) order;  // reverse post-order

  // per element context
  bool reporting, reported_mismatch, has_live_after;
  uint64_t *mut(r) cur; // live after the current element
  int32_t cur_block;
  uint32_t cur_idx;
  int32_t def_cur;

  // scratch
  struct LT(ivec, r) scope_loan, scope_var; // loans in scope, by loan
  uint32_t *mut(r) loan_stamp;
  int32_t *mut(r) loan_var; // by loan: the variable in_scope found it in
  uint32_t nstamp, stamp;
  int32_t *mut(r) sort_l; // scratch for in_scope's sort
  int32_t *mut(r) sort_v;
  uint32_t nsort;
  uint32_t *mut(r) block_stamp;
  uint32_t bstamp;
  uint32_t *mut(r) var_stamp;
  uint32_t vstamp;
  struct LT(ivec, r) queue;
  struct LT(ownvec, r) jscratch;

  // status-correlated effects: call sites by node (1..255, 0: none yet)
  // and back, and how each block's return ends (OUT_*, or a call site
  // whose status it returns as its own, negated)
  uint8_t *mut(r) site_of;
  uint8_t *mut(r) stvar; // per variable: has held a call's status
  // per variable: a parameter with an exit obligation (uninit, drop,
  // clear, an out-parameter) that the body points elsewhere: an error
  // (fail closed, h66), and its exit checks are skipped
  uint8_t *mut(r) repointed;
  // a status turned into a flag (`bool failed = f(..) != 0;`): per
  // variable, the test it holds (REL of the status against flag_k; 0 if
  // none, FLAG_MIXED if it is assigned in other ways too), and per node,
  // the comparisons whose value carries the status into one (f12)
  uint8_t *mut(r) flag_rel;
  int64_t *mut(r) flag_k;
  uint8_t *mut(r) flag_node;
  int32_t *mut(r) site_node;
  uint32_t nsites;
  // a pseudo call site for this function's own status, in a function
  // that has one: a status local whose constant differs between the two
  // sides of a join (`rc = -1; ... rc = 0; out: return rc;`) is pending
  // on it, as if it were a call's result tested by the function's caller
  // (f18). 0: none.
  uint32_t self_site;
  int32_t *mut(r) ret_out;

  // regions as an implicit lifetime (README, "Regions")
  uint8_t *mut(r) rec_region;  // by record: 0 not known yet, 1 reaches no 'region field, 2 does
  uint32_t *mut(r) rec_stamp;  // scratch for rec_reaches_region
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
  uint8_t *mut(r) escaped;
  uint32_t *mut(r) wr_rec;
  uint32_t *mut(r) wr_slot;
  uint32_t *mut(r) wr_seen;
  uint32_t wstamp;
  bool wr_top;

  // borrows tied to a parameter or the result (docs/core.md)
  // by call node: where its result goes (RD_*), for a call whose owned
  // result an out-parameter borrows from
  uint8_t *mut(r) res_dest;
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
  return F->vann[v];
}

lifetimes(r) static const char *ref(r) var_name(const struct LT(fa, r) *F, int32_t v) {
  const struct lendle_var *vars = F->vars;
  return F->tu->strs[vars[v].name];
}

lifetimes(r) static bool is_borrow_var(const struct LT(fa, r) *F, int32_t v) {
  struct ann a = var_ann(F, v);
  return ann_borrow(&a);
}

lifetimes(r) static bool is_param(const struct LT(fa, r) *F, int32_t v) {
  const struct lendle_var *vars = F->vars;
  return vars[v].param >= 0;
}

// Parameter v is an out-only borrow out-parameter (T *ref(a) *uninit out):
// the function sets *out on every path (unless out is null), without
// reading it first, as with T *own *uninit.
lifetimes(r) static bool borrow_out_only(const struct LT(fa, r) *F, int32_t v) {
  const struct lendle_var *vars = F->vars;
  if (v < 0 || vars[v].param < 0 || (uint32_t)vars[v].param >= F->self->np)
    return false;
  struct ann a = F->vann[v];
  return a.is_ptr && a.is_uninit && a.inner_kind != LENDLE_PK_OWN &&
         F->self->ilt[vars[v].param] != LT_NONE;
}

static bool bit_test(const uint64_t *b, uint32_t i) {
  return (b[i / 64] >> (i % 64)) & 1;
}
static void bit_set(uint64_t *b, uint32_t i) { b[i / 64] |= (uint64_t)1 << (i % 64); }
static void bit_reset(uint64_t *b, uint32_t i) { b[i / 64] &= ~((uint64_t)1 << (i % 64)); }

lifetimes(r) static bool live_in_has(const struct LT(fa, r) *F, int32_t b, int32_t v) {
  const uint64_t *live = F->live_in;
  return bit_test(&live[(size_t)b * F->nwords], (uint32_t)v);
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
  int32_t *h = arena_alloc(F->A, cap * sizeof(int32_t));
  memset(h, 0xff, cap * sizeof(int32_t));
  for (uint32_t i = 0; i < F->nplaces; i++) {
    if (F->places[i].pk == PK_ROOT)
      continue;
    uint32_t k = hash3(F->places[i].parent, F->places[i].pk, F->places[i].field) & (cap - 1);
    while (h[k] >= 0)
      k = (k + 1) & (cap - 1);
    h[k] = (int32_t)i;
  }
  F->phash = h;
  F->phcap = cap;
}

lifetimes(r) static int32_t place_new(struct LT(fa, r) *F) {
  if (F->nplaces == F->cplaces) {
    uint32_t cap = F->cplaces * 2 + 16;
    struct place *np = arena_alloc(F->A, cap * sizeof(struct place));
    if (F->nplaces)
      memcpy(np, F->places, F->nplaces * sizeof(struct place));
    F->places = np;
    F->cplaces = cap;
  }
  return (int32_t)F->nplaces++;
}

// The place `p` projected by pk (and field).
lifetimes(r) static bool struct_owns(struct LT(fa, r) *F, const struct ann *a);

// Array field P (a place) is the last member of a struct reached through
// a pointer: the pre-C99 struct hack (`char *own items[1]` allocated
// longer), so its size says nothing about how many elements it has.
lifetimes(r) static bool trailing_array(const struct LT(fa, r) *F, int32_t p) {
  if (F->places[p].pk != PK_FIELD || !F->places[p].has_deref)
    return false;
  lendle_id rec = F->tu->fields[F->places[p].field].rec;
  if (rec < 0)
    return false;
  struct lendle_list fs = F->tu->records[rec].fields;
  return fs.n && fs.v[fs.n - 1] == F->places[p].field;
}

// Set place C's many and loose flags from its parent's (see struct
// place): projection C is an element standing for many when it indexes an
// array of more than one (or of a size that says nothing: trailing_array),
// or dereferences a pointer used as an array.
lifetimes(r) static void elem_flags(struct LT(fa, r) *F, int32_t id) {
  int32_t parent = F->places[id].parent;
  bool many = F->places[parent].many, loose = F->places[parent].loose, step = false;
  if (F->places[id].pk == PK_INDEX) {
    lendle_id t = F->places[parent].type;
    step = !(t >= 0 && F->tu->types[t].is_array && F->tu->types[t].count == 1) ||
           trailing_array(F, parent);
  } else if (F->places[id].pk == PK_DEREF)
    step = F->places[parent].arr;
  if (step) {
    many = true;
    if (!loose) {
      struct ann ea = type_ann(F, F->places[id].type);
      loose = ann_own(&ea) || struct_owns(F, &ea);
    }
  }
  F->places[id].many = many;
  F->places[id].loose = loose;
}

lifetimes(r) static struct ann place_ann(const struct LT(fa, r) *F, int32_t p);

lifetimes(r) static int32_t place_child(struct LT(fa, r) *F, int32_t p, uint8_t pk,
                                        int32_t field) {
  if ((F->nplaces + 1) * 2 > F->phcap)
    place_rehash(F, F->phcap ? F->phcap * 2 : 256);
  uint32_t k = hash3(p, pk, field) & (F->phcap - 1);
  while (F->phash[k] >= 0) {
    int32_t q = F->phash[k];
    if (F->places[q].parent == p && F->places[q].pk == pk && F->places[q].field == field)
      return q;
    k = (k + 1) & (F->phcap - 1);
  }
  int32_t id = place_new(F);
  struct place c;
  c.parent = p;
  c.root = F->places[p].root;
  c.field = field;
  c.ord = -1;
  c.depth = (uint16_t)(F->places[p].depth + 1);
  c.pk = pk;
  c.has_deref = F->places[p].has_deref || pk == PK_DEREF;
  c.has_child = false;
  c.pk0 = F->places[p].depth == 0 ? pk : F->places[p].pk0;
  F->places[p].has_child = true;
  if (pk == PK_FIELD)
    c.type = F->tu->fields[field].type;
  else {
    lendle_id t = F->places[p].type;
    c.type = t >= 0 ? F->tu->types[t].pointee : -1;
  }
  c.arr = false;
  c.rawd = F->places[p].rawd;
  if (pk == PK_DEREF && !c.rawd) {
    struct ann pa = place_ann(F, p);
    c.rawd = ann_raw(&pa);
  }
  F->places[id] = c;
  elem_flags(F, id);
  F->phash[k] = id;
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
  return F->places[p].depth;
}
lifetimes(r) static int32_t p_root(const struct LT(fa, r) *F, int32_t p) {
  return F->places[p].root;
}
lifetimes(r) static bool p_has_deref(const struct LT(fa, r) *F, int32_t p) {
  return F->places[p].has_deref;
}

// The prefix of p with n projections.
lifetimes(r) static int32_t p_prefix(const struct LT(fa, r) *F, int32_t p, uint32_t n) {
  while (F->places[p].depth > n)
    p = F->places[p].parent;
  return p;
}

// Kind of projection k (0-based) of p.
lifetimes(r) static uint8_t p_proj(const struct LT(fa, r) *F, int32_t p, uint32_t k) {
  if (k == 0)
    return F->places[p].pk0;
  return F->places[p_prefix(F, p, k + 1)].pk;
}

lifetimes(r) static bool is_prefix(const struct LT(fa, r) *F, int32_t a, int32_t b) {
  if (F->places[a].root != F->places[b].root || F->places[a].depth > F->places[b].depth)
    return false;
  return p_prefix(F, b, F->places[a].depth) == a;
}

lifetimes(r) static bool overlap(const struct LT(fa, r) *F, int32_t a, int32_t b) {
  return is_prefix(F, a, b) || is_prefix(F, b, a);
}

lifetimes(r) static struct ann place_ann(const struct LT(fa, r) *F, int32_t p) {
  if (F->places[p].pk == PK_ROOT)
    return var_ann(F, p); // root places have the variable's id
  return type_ann(F, F->places[p].type);
}

// The annotation of the value an lvalue node names: a variable's own
// (defaults applied), else its type's.
lifetimes(r) static struct ann node_ann(const struct LT(fa, r) *F, int32_t e) {
  const struct lendle_node *n = &F->nodes[e];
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
  if (p < 0 || F->places[p].pk == PK_ROOT)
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
  if (F->places[p].ord < 0) {
    F->places[p].ord = (int32_t)F->ord_place.n;
    ivec_push(F->A, &F->ord_place, p);
  }
  return F->places[p].ord;
}

lifetimes(r) static int32_t ord_place(const struct LT(fa, r) *F, int32_t ord) {
  return F->ord_place.v[ord];
}

// A growable string.
struct lifetimes(r) sbuf {
  char *mut(r) s;
  size_t n, cap;
};

lifetimes(r) static void sb_add(const struct arena *ref(r) A, struct LT(sbuf, r) *b,
                                const char *s) {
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
  uint32_t n = F->places[p].depth;
  int32_t *path = arena_alloc(F->A, (n + 1) * sizeof(int32_t));
  for (int32_t q = p, i = (int32_t)n; i > 0; i--, q = F->places[q].parent)
    path[i - 1] = q;
  // derefs not followed by a field print as leading stars
  struct LT(sbuf, r) b = {NULL, 0, 0};
  // (what a pointer used as an array points to prints as its elements,
  // p[] and p[].f)
  for (uint32_t i = 0; i < n; i++)
    if (F->places[path[i]].pk == PK_DEREF && !F->places[F->places[path[i]].parent].arr &&
        !(i + 1 < n && F->places[path[i + 1]].pk == PK_FIELD))
      sb_add(F->A, &b, "*");
  sb_add(F->A, &b, var_name(F, F->places[p].root));
  const char *ref(r) const *ref(r) strs = F->tu->strs;
  for (uint32_t i = 0; i < n; i++) {
    uint8_t pk = F->places[path[i]].pk;
    if (pk == PK_DEREF && F->places[F->places[path[i]].parent].arr) {
      sb_add(F->A, &b, "[]");
    } else if (pk == PK_DEREF && i + 1 < n && F->places[path[i + 1]].pk == PK_FIELD) {
      sb_add(F->A, &b, "->");
      sb_add(F->A, &b, strs[F->tu->fields[F->places[path[i + 1]].field].name]);
      i++;
    } else if (pk == PK_FIELD) {
      sb_add(F->A, &b, ".");
      sb_add(F->A, &b, strs[F->tu->fields[F->places[path[i]].field].name]);
    } else if (pk == PK_INDEX) {
      sb_add(F->A, &b, "[]");
    }
  }
  return b.s;
}

// ---------------------------------------------------------------------------
// Loans and regions

lifetimes(r) static void loan_rehash(struct LT(fa, r) *F, uint32_t cap) {
  int32_t *h = arena_alloc(F->A, cap * sizeof(int32_t));
  memset(h, 0xff, cap * sizeof(int32_t));
  for (uint32_t i = 0; i < F->nloans; i++) {
    struct lkey k = F->lkeys[i];
    uint32_t j = hash3(k.tag * 7919 + k.a, k.b, k.c) & (cap - 1);
    while (h[j] >= 0)
      j = (j + 1) & (cap - 1);
    h[j] = (int32_t)i;
  }
  F->lhash = h;
  F->lhcap = cap;
}

// The loan with this key, made by `make` if it is new.
enum { LK_RSUM = 5 }; // lkey tag of a region's summary loan (region_cap)

// The loan with KEY, or -1.
lifetimes(r) static int32_t loan_find(const struct LT(fa, r) *F, struct lkey key) {
  if (!F->lhcap)
    return -1;
  uint32_t j = hash3(key.tag * 7919 + key.a, key.b, key.c) & (F->lhcap - 1);
  while (F->lhash[j] >= 0) {
    struct lkey k = F->lkeys[F->lhash[j]];
    if (k.tag == key.tag && k.a == key.a && k.b == key.b && k.c == key.c)
      return F->lhash[j];
    j = (j + 1) & (F->lhcap - 1);
  }
  return -1;
}

lifetimes(r) static int32_t loan_get(struct LT(fa, r) *F, struct lkey key,
                                     struct loan make) {
  if ((F->nloans + 1) * 2 > F->lhcap)
    loan_rehash(F, F->lhcap ? F->lhcap * 2 : 256);
  uint32_t j = hash3(key.tag * 7919 + key.a, key.b, key.c) & (F->lhcap - 1);
  while (F->lhash[j] >= 0) {
    struct lkey k = F->lkeys[F->lhash[j]];
    if (k.tag == key.tag && k.a == key.a && k.b == key.b && k.c == key.c)
      return F->lhash[j];
    j = (j + 1) & (F->lhcap - 1);
  }
  if (F->nloans == F->cloans) {
    uint32_t cap = F->cloans * 2 + 16;
    struct loan *nl = arena_alloc(F->A, cap * sizeof(struct loan));
    struct lkey *nk = arena_alloc(F->A, cap * sizeof(struct lkey));
    int32_t *nr = arena_alloc(F->A, cap * sizeof(int32_t));
    if (F->nloans) {
      memcpy(nl, F->loans, F->nloans * sizeof(struct loan));
      memcpy(nk, F->lkeys, F->nloans * sizeof(struct lkey));
      memcpy(nr, F->lroot, F->nloans * sizeof(int32_t));
    }
    F->loans = nl;
    F->lkeys = nk;
    F->lroot = nr;
    F->cloans = cap;
  }
  int32_t id = (int32_t)F->nloans++;
  F->loans[id] = make;
  F->lkeys[id] = key;
  F->lroot[id] = make.place >= 0 && F->places[make.place].has_deref ? F->places[make.place].root : -1;
  F->lhash[j] = id;
  return id;
}

lifetimes(r) static int32_t mk_loan(struct LT(fa, r) *F, int32_t site, lendle_loc loc,
                                    int32_t p, bool mut) {
  struct lkey k = {1, site, p, mut};
  struct loan l = {p, -1, -1, LT_NONE, loc, mut};
  if (F->places[p].has_deref)
    F->deref_loans[F->places[p].root] = 1;
  return loan_get(F, k, l);
}

lifetimes(r) static int32_t mk_param_loan(struct LT(fa, r) *F, int32_t var, lendle_id lt) {
  struct lkey k = {2, var, lt, 0};
  const struct lendle_var *vars = F->vars;
  struct loan l = {-1, -1, var, lt, vars[var].loc, false};
  return loan_get(F, k, l);
}

lifetimes(r) static int32_t mk_region_loan(struct LT(fa, r) *F, int32_t site,
                                           int32_t region) {
  struct lkey k = {3, site, region, 0};
  const struct lendle_node *nodes = F->nodes;
  struct loan l = {-1, region, -1, LT_NONE, nodes[site].loc, false};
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
  const struct lendle_node *nodes = F->nodes;
  struct loan l = {-1, -1, BASE_REGION, F->T->s_region, nodes[site].loc, false};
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
  const struct lendle_node *nodes = F->nodes;
  struct loan l = {-1, -1, VA_LOAN, LT_VA, nodes[site].loc, false};
  return loan_get(F, k, l);
}

// A call's owned result, which an out-parameter borrows from (ref(return)):
// a loan standing for "the result", until the result is stored somewhere
// (res_bind makes it a borrow of that place). Parameter-style, under
// 'return, which only this function's own ref(return) out-parameters have.
enum { RES_LOAN = 0x7ffffffc };
lifetimes(r) static int32_t mk_res_loan(struct LT(fa, r) *F, int32_t site, bool mut) {
  struct lkey k = {7, site, 0, mut};
  const struct lendle_node *nodes = F->nodes;
  struct loan l = {-1, -1, RES_LOAN, F->T->s_return, nodes[site].loc, mut};
  return loan_get(F, k, l);
}

lifetimes(r) static int32_t region_id_for(struct LT(fa, r) *F, int32_t site) {
  if (F->region_of[site] < 0) {
    const struct lendle_node *nodes = F->nodes;
    F->region_of[site] = (int32_t)F->region_locs.n;
    ivec_push(F->A, &F->region_locs, (int32_t)nodes[site].loc);
  }
  return F->region_of[site];
}

// ---------------------------------------------------------------------------
// State operations

lifetimes(r) static const struct iset *ref(r) vm_get(const struct LT(vmap, r) *m,
                                                     int32_t var) {
  uint32_t lo = 0, hi = m->n;
  while (lo < hi) {
    uint32_t mid = (lo + hi) / 2;
    if (m->v[mid].var < var)
      lo = mid + 1;
    else
      hi = mid;
  }
  return lo < m->n && m->v[lo].var == var ? m->v[lo].s : NULL;
}

// Index of var's entry, inserting an empty one if needed.
lifetimes(r) static uint32_t vm_slot(const struct arena *ref(r) A, struct LT(vmap, r) *m,
                                     int32_t var) {
  uint32_t lo = 0, hi = m->n;
  while (lo < hi) {
    uint32_t mid = (lo + hi) / 2;
    if (m->v[mid].var < var)
      lo = mid + 1;
    else
      hi = mid;
  }
  if (lo < m->n && m->v[lo].var == var)
    return lo;
  if (m->n == m->cap) {
    uint32_t cap = m->cap ? m->cap * 2 : 8;
    struct LT(vent, r) *nv = arena_alloc(A, cap * sizeof(struct LT(vent, r)));
    if (m->n)
      memcpy(nv, m->v, m->n * sizeof(struct LT(vent, r)));
    m->v = nv;
    m->cap = cap;
  }
  for (uint32_t i = m->n; i > lo; i--)
    m->v[i] = m->v[i - 1];
  m->v[lo].var = var;
  m->v[lo].s = NULL;
  m->n++;
  return lo;
}

lifetimes(r) static void vm_set(const struct arena *ref(r) A, struct LT(vmap, r) *m,
                                int32_t var, const struct iset *ref(r) s) {
  uint32_t i = vm_slot(A, m, var);
  m->v[i].s = s;
}

lifetimes(r) static void vm_union(const struct arena *ref(r) A, struct LT(vmap, r) *m,
                                  int32_t var, const struct iset *ref(r) s) {
  uint32_t i = vm_slot(A, m, var);
  m->v[i].s = iset_union(A, m->v[i].s, s);
}

lifetimes(r) static void vm_erase(struct LT(vmap, r) *m, int32_t var) {
  for (uint32_t i = 0; i < m->n; i++)
    if (m->v[i].var == var) {
      for (uint32_t k = i; k + 1 < m->n; k++)
        m->v[k] = m->v[k + 1];
      m->n--;
      return;
    }
}

lifetimes(r) static bool vm_eq(const struct LT(vmap, r) *a,
                               const struct LT(vmap, r) *b) {
  if (a->n != b->n)
    return false;
  for (uint32_t i = 0; i < a->n; i++)
    if (a->v[i].var != b->v[i].var || !iset_eq(a->v[i].s, b->v[i].s))
      return false;
  return true;
}

lifetimes(r) static void vm_copy(const struct arena *ref(r) A, struct LT(vmap, r) *d,
                                 const struct LT(vmap, r) *s) {
  if (s->n > d->cap) {
    uint32_t cap = s->n + s->n / 2 + 4;
    d->v = arena_alloc(A, cap * sizeof(struct LT(vent, r)));
    d->cap = cap;
  }
  if (s->n)
    memcpy(d->v, s->v, s->n * sizeof(struct LT(vent, r)));
  d->n = s->n;
}

// Drop entries whose set is empty.
lifetimes(r) static void vm_drop_empty(struct LT(vmap, r) *m) {
  uint32_t k = 0;
  for (uint32_t i = 0; i < m->n; i++)
    if (iset_size(m->v[i].s))
      m->v[k++] = m->v[i];
  m->n = k;
}

// Variable d's loan set gets loans s: remember d as a holder of loans
// through other variables.
lifetimes(r) static void note_holders(struct LT(fa, r) *F, int32_t d, const struct iset *s) {
  const struct arena *A = F->A;
  for (uint32_t i = 0; i < iset_size(s); i++) {
    int32_t v = F->lroot[s->v[i]];
    if (v < 0 || F->holders_all[v])
      continue;
    bool seen = false;
    for (uint32_t k = 0; k < F->holders[v].n && !seen; k++)
      seen = F->holders[v].v[k] == d;
    if (seen)
      continue;
    if (F->holders[v].n >= 64)
      F->holders_all[v] = 1;
    else
      ivec_push(A, &F->holders[v], d);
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
lifetimes(r) static int32_t region_group(const struct LT(fa, r) *F, int32_t l) {
  const struct loan *L = &F->loans[l];
  return L->region >= 0 ? L->region : L->param == BASE_REGION ? -2 : -1;
}
lifetimes(r) static const struct iset *ref(r) region_cap(const struct LT(fa, r) *F,
                                                         const struct iset *ref(r) ls) {
  uint32_t n = iset_size(ls);
  if (n <= 1)
    return ls;
  int32_t key[RGROUPS];
  uint32_t cnt[RGROUPS], ng = 0;
  bool sum[RGROUPS], any = false;
  for (uint32_t i = 0; i < n; i++) {
    int32_t g = region_group(F, ls->v[i]);
    if (g == -1)
      continue;
    uint32_t j = 0;
    while (j < ng && key[j] != g)
      j++;
    if (j == ng) {
      if (ng == RGROUPS)
        continue;
      key[ng] = g;
      sum[ng] = false;
      cnt[ng++] = 0;
    }
    cnt[j]++;
    if (F->lkeys[ls->v[i]].tag == LK_RSUM)
      sum[j] = true;
    if (sum[j] ? cnt[j] > 1 : cnt[j] > RCAP)
      any = true;
  }
  if (!any)
    return ls;
  int32_t rep[RGROUPS];
  for (uint32_t j = 0; j < ng; j++) {
    rep[j] = -1;
    if (sum[j] ? cnt[j] > 1 : cnt[j] > RCAP) {
      struct lkey k = {LK_RSUM, key[j], 0, 0};
      rep[j] = loan_find(F, k); // made with the region's first loan
    }
  }
  const struct iset *out = NULL;
  for (uint32_t i = 0; i < n; i++) {
    int32_t g = region_group(F, ls->v[i]);
    uint32_t j = 0;
    while (g != -1 && j < ng && key[j] != g)
      j++;
    if (g != -1 && j < ng && rep[j] >= 0 && ls->v[i] != rep[j])
      continue;
    out = iset_add(F->A, out, ls->v[i]);
  }
  for (uint32_t j = 0; j < ng; j++)
    if (rep[j] >= 0)
      out = iset_add(F->A, out, rep[j]);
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

static bool ivec_has_sorted(const struct LT(ivec, _) *v, int32_t x) {
  uint32_t lo = 0, hi = v->n;
  while (lo < hi) {
    uint32_t mid = (lo + hi) / 2;
    if (v->v[mid] < x)
      lo = mid + 1;
    else
      hi = mid;
  }
  return lo < v->n && v->v[lo] == x;
}

lifetimes(r) static bool ivec_insert_sorted(const struct arena *ref(r) A,
                                            struct LT(ivec, r) *v, int32_t x) {
  uint32_t lo = 0, hi = v->n;
  while (lo < hi) {
    uint32_t mid = (lo + hi) / 2;
    if (v->v[mid] < x)
      lo = mid + 1;
    else
      hi = mid;
  }
  if (lo < v->n && v->v[lo] == x)
    return false;
  ivec_reserve(A, v, v->n + 1);
  for (uint32_t i = v->n; i > lo; i--)
    v->v[i] = v->v[i - 1];
  v->v[lo] = x;
  v->n++;
  return true;
}

lifetimes(r) static void ivec_erase_sorted(struct LT(ivec, r) *v, int32_t x) {
  for (uint32_t i = 0; i < v->n; i++)
    if (v->v[i] == x) {
      for (uint32_t k = i; k + 1 < v->n; k++)
        v->v[k] = v->v[k + 1];
      v->n--;
      return;
    }
}

lifetimes(r) static void ivec_copy(const struct arena *ref(r) A, struct LT(ivec, r) *d,
                                   const struct LT(ivec, r) *s) {
  d->n = 0;
  ivec_reserve(A, d, s->n);
  if (s->n)
    memcpy(d->v, s->v, s->n * sizeof(int32_t));
  d->n = s->n;
}

static bool ivec_eq(const struct LT(ivec, _) *a, const struct LT(ivec, _) *b) {
  return a->n == b->n && (a->n == 0 || memcmp(a->v, b->v, a->n * sizeof(int32_t)) == 0);
}

lifetimes(r) static void own_reserve(const struct arena *ref(r) A, struct LT(ownvec, r) *o,
                                     uint32_t need) {
  if (need <= o->cap)
    return;
  uint32_t cap = o->cap ? o->cap * 2 : 8;
  while (cap < need)
    cap *= 2;
  struct ownent *nv = arena_alloc(A, cap * sizeof(struct ownent));
  if (o->n)
    memcpy(nv, o->v, o->n * sizeof(struct ownent));
  o->v = nv;
  o->cap = cap;
}

// Index of the entry for ord, or where it would go (*found = false).
lifetimes(r) static uint32_t own_find(const struct LT(ownvec, r) *o, int32_t ord,
                                      bool *found) {
  uint32_t lo = 0, hi = o->n;
  while (lo < hi) {
    uint32_t mid = (lo + hi) / 2;
    if (o->v[mid].ord < ord)
      lo = mid + 1;
    else
      hi = mid;
  }
  *found = lo < o->n && o->v[lo].ord == ord;
  return lo;
}

lifetimes(r) static void own_erase_at(struct LT(ownvec, r) *o, uint32_t i) {
  for (uint32_t k = i; k + 1 < o->n; k++)
    o->v[k] = o->v[k + 1];
  o->n--;
}

// What variable v points to is no longer known to be fresh or zeroed.
lifetimes(r) static void mem_forget(struct LT(state, r) *S, int32_t v) {
  ivec_erase_sorted(&S->fresh, v);
  ivec_erase_sorted(&S->zeroed, v);
}

lifetimes(r) static void state_copy(const struct arena *ref(r) A, struct LT(state, r) *d,
                                    const struct LT(state, r) *s) {
  d->reached = s->reached;
  d->owned.n = 0;
  own_reserve(A, &d->owned, s->owned.n);
  if (s->owned.n)
    memcpy(d->owned.v, s->owned.v, s->owned.n * sizeof(struct ownent));
  d->owned.n = s->owned.n;
  ivec_copy(A, &d->fresh, &s->fresh);
  ivec_copy(A, &d->zeroed, &s->zeroed);
  vm_copy(A, &d->outer, &s->outer);
  vm_copy(A, &d->inner, &s->inner);
  vm_copy(A, &d->marks, &s->marks);
  vm_copy(A, &d->alias, &s->alias);
  vm_copy(A, &d->same, &s->same);
  vm_copy(A, &d->status, &s->status);
  vm_copy(A, &d->okv, &s->okv);
  vm_copy(A, &d->stl, &s->stl);
  ivec_copy(A, &d->regions, &s->regions);
}

lifetimes(r) static void state_clear(struct LT(state, r) *s) {
  s->reached = false;
  s->owned.n = s->fresh.n = s->zeroed.n = s->regions.n = 0;
  s->outer.n = s->inner.n = s->marks.n = s->alias.n = s->same.n = 0;
  s->status.n = s->okv.n = s->stl.n = 0;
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
    if (a->owned.v[i].ord != b->owned.v[i].ord || a->owned.v[i].bits != b->owned.v[i].bits ||
        a->owned.v[i].ver != b->owned.v[i].ver || a->owned.v[i].okb != b->owned.v[i].okb ||
        a->owned.v[i].errb != b->owned.v[i].errb)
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
  for (int32_t q = p; F->places[q].depth > k; q = F->places[q].parent)
    if (F->places[q].pk != PK_FIELD && !(F->places[q].pk == PK_INDEX && !F->places[q].many))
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
    if (iset_size(as) != 1 || as->v[0] == ALIAS_UNKNOWN || as->v[0] == p)
      break;
    p = as->v[0];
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
  if (F->places[p].rawd) {
    o.bits = INIT; // (through a raw pointer: whatever unsafe code says)
    return o;
  }
  int32_t ord = place_ord(F, p);
  bool found;
  uint32_t i = own_find(&S->owned, ord, &found);
  if (found) {
    o.bits = S->owned.v[i].bits;
    o.where = S->owned.v[i].where;
    o.ver = S->owned.v[i].ver;
    return o;
  }
  uint32_t n = p_depth(F, p);
  const struct lendle_var *vars = F->vars;
  int32_t root = p_root(F, p);
  if (fields_only(F, p, 0) && vars[root].local && !is_param(F, root))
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
  if (F->places[p].rawd)
    return; // (through a raw pointer: not tracked)
  if (F->places[p].loose) {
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
    own_reserve(F->A, &S->owned, S->owned.n + 1);
    for (uint32_t k = S->owned.n; k > i; k--)
      S->owned.v[k] = S->owned.v[k - 1];
    S->owned.n++;
    S->owned.v[i].ord = ord;
  }
  S->owned.v[i].bits = bits;
  S->owned.v[i].where = where;
  S->owned.v[i].ver = S->owned.v[i].okb = S->owned.v[i].errb = 0;
  S->owned.v[i].via = -1;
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
  return F->places[p].loose || F->places[canon(F, S, p)].loose;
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
  if (!F->places[p].has_child || !S->alias.n ||
      S->alias.v[S->alias.n - 1].var < (int32_t)F->fn->nvars)
    return;
  uint32_t k = 0, dp = p_depth(F, p);
  for (uint32_t i = 0; i < S->alias.n; i++) {
    int32_t q = S->alias.v[i].var;
    if (q >= (int32_t)F->fn->nvars && p_depth(F, q) > dp && is_prefix(F, p, q))
      continue;
    S->alias.v[k++] = S->alias.v[i];
  }
  S->alias.n = k;
}

// Forget the ownership states of places below P (and the pointers kept
// there).
lifetimes(r) static void erase_sub1(struct LT(fa, r) *F, struct LT(state, r) *S,
                                    int32_t p) {
  // (below an element of many is what every element holds: one element
  // changing leaves the others' as they were)
  if (!F->places[p].has_child || F->places[p].loose)
    return;
  alias_forget_below(F, S, p);
  uint32_t k = 0, dp = p_depth(F, p);
  for (uint32_t i = 0; i < S->owned.n; i++) {
    int32_t q = ord_place(F, S->owned.v[i].ord);
    if (p_depth(F, q) > dp && is_prefix(F, p, q))
      continue;
    S->owned.v[k++] = S->owned.v[i];
  }
  S->owned.n = k;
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
  if (F->rec_owns[rec])
    return F->rec_owns[rec] == 2;
  const struct lendle_record *R = &F->tu->records[rec];
  bool r = false;
  if (R->has_def && !R->is_union)
    for (uint32_t i = 0; i < R->fields.n && !r; i++) {
      lendle_id ft = F->tu->fields[R->fields.v[i]].type;
      struct ann fa = type_ann(F, ft);
      // (a one-element array field is its element: struct place, loose)
      bool one = fa.is_array && ft >= 0 && F->tu->types[ft].count == 1;
      if (ann_own(&fa) && (!fa.is_array || one))
        r = true;
      else if (!fa.is_ptr && (!fa.is_array || one) && fa.rec >= 0)
        r = rec_has_own(F, fa.rec, depth + 1);
    }
  F->rec_owns[rec] = r ? 2 : 1;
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
lifetimes(r) static int32_t field_place(struct LT(fa, r) *F, int32_t sp, int32_t f, struct ann *fa) {
  lendle_id ft = F->tu->fields[f].type;
  *fa = type_ann(F, ft);
  int32_t fp = p_field(F, sp, f);
  if (!fa->is_array || fa->is_ptr)
    return fp;
  if (ft < 0 || F->tu->types[ft].count != 1)
    return -1;
  int32_t ep = p_index(F, fp);
  *fa = type_ann(F, F->places[ep].type);
  return ep;
}

// Whether a record reaches a 'region borrow field: directly, in a struct
// member, or through a pointer (owned or borrowed) to another struct.
// Region memory read out of a parameter's struct belongs to the function's
// implicit 'region (README, "Regions").
lifetimes(r) static bool type_reaches_region(struct LT(fa, r) *F, lendle_id type, uint32_t depth);
lifetimes(r) static bool rec_dfs_region(struct LT(fa, r) *F, lendle_id rec) {
  if (rec < 0 || F->rec_stamp[rec] == F->rstamp)
    return false;
  F->rec_stamp[rec] = F->rstamp;
  if (F->rec_region[rec])
    return F->rec_region[rec] == 2;
  const struct lendle_record *R = &F->tu->records[rec];
  if (!R->has_def)
    return false;
  for (uint32_t i = 0; i < R->fields.n; i++) {
    lendle_id ft = F->tu->fields[R->fields.v[i]].type;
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
    const struct lendle_type *t = &F->tu->types[type];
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
  if (!F->rec_region[rec]) {
    F->rstamp++;
    F->rec_region[rec] = rec_dfs_region(F, rec) ? 2 : 1;
  }
  return F->rec_region[rec] == 2;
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
  return found && (S->owned.v[i].bits & (MOVED | FREED));
}

// erase_sub, but owned places that are moved out or freed stay that way:
// lending a struct with a dead field is an error (BorrowPartial), and the
// callee isn't taken to have repaired it.
lifetimes(r) static void erase_live1(struct LT(fa, r) *F, struct LT(state, r) *S, int32_t p) {
  if (!F->places[p].has_child || F->places[p].loose)
    return;
  alias_forget_below(F, S, p);
  uint32_t k = 0, dp = p_depth(F, p);
  for (uint32_t i = 0; i < S->owned.n; i++) {
    int32_t q = ord_place(F, S->owned.v[i].ord);
    if (p_depth(F, q) > dp && is_prefix(F, p, q) && !(S->owned.v[i].bits & (MOVED | FREED)))
      continue;
    S->owned.v[k++] = S->owned.v[i];
  }
  S->owned.n = k;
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
    const struct iset *t = S->same.v[i].s;
    if (iset_size(t) && is_prefix(F, p, t->v[0]))
      vm_erase(&S->same, S->same.v[i].var);
  }
}

lifetimes(r) static void set_fields(struct LT(fa, r) *F, struct LT(state, r) *S,
                                    int32_t p, lendle_id rec, uint8_t bits, lendle_loc loc,
                                    uint32_t depth, bool keep_dead) {
  const struct lendle_record *R = &F->tu->records[rec];
  if (!R->has_def || R->is_union || depth > FIELD_DEPTH)
    return;
  for (uint32_t i = 0; i < R->fields.n; i++) {
    struct ann fa;
    int32_t fp = field_place(F, p, R->fields.v[i], &fa);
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
  const struct lendle_record *R = &F->tu->records[rec];
  if (!R->has_def || R->is_union || depth > FIELD_DEPTH)
    return -1;
  for (uint32_t i = 0; i < R->fields.n; i++) {
    struct ann fa;
    int32_t fp = field_place(F, sp, R->fields.v[i], &fa);
    if (fp < 0)
      continue;
    if (ann_own(&fa) && !fa.is_array) {
      uint8_t ob = lookup_own(F, S, fp).bits;
      // (an element of many: only what holds for every one of them, see
      // none_released; moved out or freed is a put-back duty)
      if (loose_at(F, S, fp) ? (ob & bits & (MOVED | FREED | NUL)) ||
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
  const struct lendle_record *R = &F->tu->records[rec];
  if (!R->has_def || R->is_union || depth > FIELD_DEPTH)
    return false;
  bool changed = false;
  for (uint32_t i = 0; i < R->fields.n; i++) {
    struct ann fa;
    int32_t fp = field_place(F, sp, R->fields.v[i], &fa);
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
  while (e >= 0 && (F->nodes[e].kind == LENDLE_N_ICAST || F->nodes[e].kind == LENDLE_N_FULL) &&
         !(F->nodes[e].flags & LENDLE_F_ICONST))
    e = F->nodes[e].a;
  if (e < 0 || !(F->nodes[e].flags & LENDLE_F_ICONST))
    return false;
  *k = F->nodes[e].ival;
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
  return &F->sigs[F->nodes[F->site_node[site]].sig];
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
    return iset_size(s) == 1 ? s->v[0] : 0;
  const struct iset *o = vm_get(&S->okv, var);
  if (!F->self_site || iset_size(o) != 1 || (o->v[0] != OUT_OK && o->v[0] != OUT_ERR))
    return 0;
  return decided((int32_t)F->self_site, (uint8_t)o->v[0]);
}

// Join `from` into `into`; whether `into` changed (ignoring move/free
// locations). A place on one side only is joined with the other side's
// default for it.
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
  enum { JMAX = 4 };
  struct {
    int32_t var, m, x, y, st;
    uint8_t xo, yo;
    bool repend;
  } J[JMAX];
  uint32_t nj = 0;
  // (a status local without a call's status, holding a constant that
  // says how returning it would come out, counts as decided under this
  // function's own test: join_status)
  for (uint32_t i = 0; i < into->status.n + into->okv.n && nj < JMAX; i++) {
    bool st = i < into->status.n;
    int32_t var = st ? into->status.v[i].var : into->okv.v[i - into->status.n].var;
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
    for (uint32_t k = 0; k < nj; k++)
      clash |= (jx && J[k].x == jx) || (jy && J[k].y == jy) || (jm && J[k].m == jm) ||
               (repend && J[k].repend);
    if (clash)
      continue;
    J[nj].var = var;
    J[nj].m = jm;
    J[nj].x = jx;
    J[nj].y = jy;
    J[nj].st = jst;
    J[nj].xo = jxo;
    J[nj].yo = jyo;
    J[nj].repend = repend;
    nj++;
  }
  // No variable, but each side's only pending call site has the same test
  // (the arms of `c ? f(&b) : g(&b)`): merge them too. Nothing else can
  // refer to either site alone afterwards, as neither ran on the other
  // side.
  if (nj == 0 && F->nsites > 1) {
    int32_t x = 0, y = 0;
    bool one = true;
    for (uint32_t i = 0; i < into->owned.n && one; i++)
      if (into->owned.v[i].ver)
        one = !x || x == into->owned.v[i].ver, x = into->owned.v[i].ver;
    for (uint32_t i = 0; i < from->owned.n && one; i++)
      if (from->owned.v[i].ver)
        one = !y || y == from->owned.v[i].ver, y = from->owned.v[i].ver;
    if (one && x && y && x != y && same_pred(F, x, y)) {
      J[0].var = -1;
      J[0].m = x < y ? x : y;
      J[0].x = x;
      J[0].y = y;
      J[0].st = 0;
      J[0].xo = J[0].yo = 0;
      J[0].repend = false;
      nj = 1;
    }
  }
  int32_t krep = -1;
  for (uint32_t k = 0; k < nj && krep < 0; k++)
    if (J[k].repend)
      krep = (int32_t)k;
  bool selfrep = krep >= 0 && J[krep].m == (int32_t)F->self_site;
  // (the pseudo site pending on one side: an untagged entry that differs
  // is joined as each side's outcomes have it, as for a repend)
  int32_t kself = -1;
  for (uint32_t k = 0; k < nj; k++)
    if (F->self_site && J[k].m == (int32_t)F->self_site)
      kself = (int32_t)k;
  struct LT(ownvec, r) out = F->jscratch;
  out.n = 0;
  own_reserve(F->A, &out, into->owned.n + from->owned.n);
  uint32_t a = 0, b = 0;
  while (a < into->owned.n || b < from->owned.n) {
    // (a status tag survives a join only if both sides have it, or the
    // other side has decided that status)
    bool ina = b == from->owned.n || (a < into->owned.n && into->owned.v[a].ord < from->owned.v[b].ord);
    bool inb = !ina && (a == into->owned.n || from->owned.v[b].ord < into->owned.v[a].ord);
    struct ownent e, f;
    if (ina) {
      e = into->owned.v[a];
      f = e;
      f.bits = lookup_own(F, from, ord_place(F, e.ord)).bits;
      f.where = 0;
      f.ver = f.okb = f.errb = 0;
      f.via = -1;
    } else if (inb) {
      f = from->owned.v[b];
      struct owninfo d = lookup_own(F, into, ord_place(F, f.ord));
      e = f;
      e.bits = d.bits;
      e.where = d.where;
      e.ver = e.okb = e.errb = 0;
      e.via = -1;
    } else {
      e = into->owned.v[a];
      f = from->owned.v[b];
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
    for (uint32_t k = 0; k < nj; k++) {
      if (J[k].m && e.ver && e.ver == J[k].x)
        kx = (int32_t)k;
      if (J[k].m && f.ver && f.ver == J[k].y)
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
      m.ver = (uint8_t)J[kk].m;
      m.okb = m.errb = 0;
      if (ta) {
        m.okb |= e.okb;
        m.errb |= e.errb;
      } else {
        fold_out(&m, J[kk].xo, e.bits);
      }
      if (tb) {
        m.okb |= f.okb;
        m.errb |= f.errb;
      } else {
        fold_out(&m, J[kk].yo, f.bits);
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
    out.v[out.n++] = m;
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
    if (!ivec_has_sorted(&into->fresh, from->fresh.v[i]))
      changed |= join_fresh_fields(F, into, from, from->fresh.v[i]);
  for (uint32_t i = 0; i < into->fresh.n; i++)
    if (!ivec_has_sorted(&from->fresh, into->fresh.v[i]))
      changed |= join_fresh_fields(F, into, from, into->fresh.v[i]);
  for (uint32_t i = 0; i < from->fresh.n; i++)
    if (ivec_insert_sorted(F->A, &into->fresh, from->fresh.v[i]))
      changed = true;
  // zeroed only if zeroed on both sides
  for (uint32_t i = into->zeroed.n; i-- > 0;)
    if (!ivec_has_sorted(&from->zeroed, into->zeroed.v[i])) {
      ivec_erase_sorted(&into->zeroed, into->zeroed.v[i]);
      changed = true;
    }
  {
  const struct LT(vmap, r) *ref(_) srcs[4] = {&from->outer, &from->inner, &from->marks,
                                              &from->alias};
  struct LT(vmap, r) *mut(_) dsts[4] = {&into->outer, &into->inner, &into->marks, &into->alias};
  for (int m = 0; m < 4; m++) {
    const struct LT(vmap, r) *src = srcs[m];
    for (uint32_t i = 0; i < src->n; i++) {
      if (!iset_size(src->v[i].s))
        continue;
      uint32_t j = vm_slot(F->A, dsts[m], src->v[i].var);
      const struct iset *old = dsts[m]->v[j].s;
      const struct iset *u = iset_union(F->A, old, src->v[i].s);
      // a field's or element's pointer not known on the other side may
      // point anywhere there
      if (m == 3 && !old && src->v[i].var >= (int32_t)F->fn->nvars)
        u = iset_add(F->A, u, ALIAS_UNKNOWN);
      if (m == 3)
        u = alias_cap(F, u, -1);
      else if (m < 2)
        u = region_cap(F, u);
      if (iset_size(u) != iset_size(old))
        changed = true;
      dsts[m]->v[j].s = u;
    }
  }
  }
  for (uint32_t i = 0; i < into->alias.n; i++) {
    int32_t q = into->alias.v[i].var;
    if (q >= (int32_t)F->fn->nvars && iset_size(into->alias.v[i].s) &&
        !iset_has(into->alias.v[i].s, ALIAS_UNKNOWN) && !iset_size(vm_get(&from->alias, q))) {
      into->alias.v[i].s = alias_cap(F, iset_add(F->A, into->alias.v[i].s, ALIAS_UNKNOWN), -1);
      changed = true;
    }
  }
  // a status: the call sites of both sides, and 0 (something else) for a
  // side that has none; what it would mean as this function's result,
  // only if both sides agree
  for (uint32_t i = 0; i < into->status.n; i++)
    if (!vm_get(&from->status, into->status.v[i].var) && !iset_has(into->status.v[i].s, 0)) {
      into->status.v[i].s = iset_add(F->A, into->status.v[i].s, 0);
      changed = true;
    }
  for (uint32_t i = 0; i < from->status.n; i++) {
    const struct iset *old = vm_get(&into->status, from->status.v[i].var);
    const struct iset *u = iset_union(F->A, old ? old : iset_one(F->A, 0), from->status.v[i].s);
    for (uint32_t k = 0; k < nj; k++)
      if (from->status.v[i].var == J[k].var)
        u = iset_one(F->A, J[k].st ? J[k].st : J[k].m); // see above
    if (!iset_eq(u, old)) {
      vm_set(F->A, &into->status, from->status.v[i].var, u);
      changed = true;
    }
  }
  // a status variable joined on the pseudo site with no status of its own
  // on the from side; and on the pseudo site pending anew, what other
  // variables held of it is about the old values (a copy of the local)
  for (uint32_t k = 0; k < nj; k++)
    if (J[k].var >= 0 && !vm_get(&from->status, J[k].var)) {
      vm_set(F->A, &into->status, J[k].var, iset_one(F->A, J[k].st ? J[k].st : J[k].m));
      changed = true;
    }
  if (selfrep)
    for (uint32_t i = into->status.n; i-- > 0;) {
      const struct iset *t = into->status.v[i].s;
      if (into->status.v[i].var == J[krep].var || iset_size(t) != 1)
        continue;
      int32_t x = t->v[0];
      if (x == (int32_t)F->self_site || (is_decided(x) && decided_site(x) == (int32_t)F->self_site)) {
        vm_erase(&into->status, into->status.v[i].var);
        changed = true;
      }
    }
  for (uint32_t i = into->okv.n; i-- > 0;)
    if (!iset_eq(into->okv.v[i].s, vm_get(&from->okv, into->okv.v[i].var))) {
      vm_erase(&into->okv, into->okv.v[i].var);
      changed = true;
    }
  for (uint32_t i = into->stl.n; i-- > 0;)
    if (!iset_eq(into->stl.v[i].s, vm_get(&from->stl, into->stl.v[i].var))) {
      vm_erase(&into->stl, into->stl.v[i].var);
      changed = true;
    }
  // what a borrow equals holds after the join only if it held on both sides
  for (uint32_t i = into->same.n; i-- > 0;) {
    const struct iset *a = into->same.v[i].s, *b = vm_get(&from->same, into->same.v[i].var);
    if (iset_size(b) != 1 || iset_size(a) != 1 || b->v[0] != a->v[0]) {
      vm_erase(&into->same, into->same.v[i].var);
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
  if (F->has_val[e])
    return F->vals[e];
  const struct lendle_node *n = &F->nodes[e];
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
  const struct lendle_node *nodes = F->nodes;
  const struct lendle_node *n = &nodes[e];
  if (n->kind == LENDLE_N_VAR) {
    const struct lendle_var *vars = F->vars;
    return vars[n->var].local ? n->var : -1;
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
  const struct lendle_node *nodes = F->nodes;
  const struct lendle_node *n = &nodes[e];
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
    return pointee_of(F, S, (nodes[n->a].flags & LENDLE_F_PTR) ? n->a : n->b);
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
  const struct lendle_node *nodes = F->nodes;
  for (int d = 0; e >= 0 && d < 64; d++) {
    const struct lendle_node *n = &nodes[e];
    if (!ptr) {
      if (n->kind == LENDLE_N_VAR)
        return F->vars[n->var].local ? UT_NONE : UT_GLOBAL;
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
      e = (nodes[n->a].flags & LENDLE_F_PTR) ? n->a : n->b;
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
  const struct lendle_node *nodes = F->nodes;
  const struct lendle_var *vars = F->vars;
  uint32_t total = 0;
  F->estart = arena_alloc(F->A, (fn->nblocks + 1) * sizeof(uint32_t));
  for (uint32_t b = 0; b < fn->nblocks; b++) {
    F->estart[b] = total;
    total += fn->blocks[b].nelems;
  }
  F->estart[fn->nblocks] = total;
  // &end given to strtol's endptr isn't a use of end: strtol only writes
  // it (so a loop that frees the string isn't held up by last turn's end),
  // and the call defines it
  uint8_t *out_only = arena_zalloc(F->A, fn->nnodes + 1);
  int32_t *out_def = arena_alloc(F->A, (fn->nnodes + 1) * sizeof(int32_t));
  for (uint32_t k = 0; k < fn->nnodes; k++)
    out_def[k] = -1;
  for (uint32_t k = 0; k < fn->nnodes; k++) {
    const struct lendle_node *c = &nodes[k];
    if (c->kind != LENDLE_N_CALL || c->sig < 0)
      continue;
    const struct LT(sig, r) *cs = &F->sigs[c->sig];
    for (uint32_t i = 0; i < c->list.n / 2 && i < cs->np; i++) {
      // strtol's endptr, T *ref(a) *uninit out
      bool wo = (cs->builtin == B_STRTOL && (int32_t)i == cs->out_i) ||
                (cs->ilt[i] != LT_NONE && cs->params[i].is_uninit &&
                 cs->params[i].when == LENDLE_WHEN_ALWAYS && !cs->params[i].pointee_const);
      if (!wo)
        continue;
      int32_t x = c->list.v[2 * i];
      while (x >= 0 && (nodes[x].kind == LENDLE_N_ICAST || nodes[x].kind == LENDLE_N_ECAST))
        x = nodes[x].a;
      if (x >= 0 && nodes[x].kind == LENDLE_N_UNARY && nodes[x].op == LENDLE_U_ADDR &&
          nodes[x].a >= 0 && nodes[nodes[x].a].kind == LENDLE_N_VAR &&
          vars[nodes[nodes[x].a].var].local && out_def[k] < 0) {
        out_only[nodes[x].a] = 1;
        out_def[k] = nodes[nodes[x].a].var;
      }
    }
  }
  F->gen_var = arena_alloc(F->A, (total + 1) * sizeof(int32_t));
  F->gen_node = arena_alloc(F->A, (total + 1) * sizeof(int32_t));
  F->def_var = arena_alloc(F->A, (total + 1) * sizeof(int32_t));
  for (uint32_t b = 0; b < fn->nblocks; b++) {
    const struct lendle_block *bb = &fn->blocks[b];
    for (uint32_t i = 0; i < bb->nelems; i++) {
      uint32_t e = F->estart[b] + i;
      F->gen_var[e] = F->gen_node[e] = F->def_var[e] = -1;
      const struct lendle_elem *el = &bb->elems[i];
      if (el->kind == LENDLE_E_END) {
        F->def_var[e] = el->var;
        continue;
      }
      const struct lendle_node *n = &nodes[el->node];
      if (out_def[el->node] >= 0)
        F->def_var[e] = out_def[el->node];
      if (n->kind == LENDLE_N_VAR) {
        if (vars[n->var].local && !(n->flags & LENDLE_F_ASSIGN_LHS) && !out_only[el->node]) {
          F->gen_var[e] = n->var;
          F->gen_node[e] = el->node;
        }
      } else if (n->kind == LENDLE_N_BINARY && n->op == LENDLE_B_ASSIGN) {
        if (nodes[n->a].kind == LENDLE_N_VAR)
          F->def_var[e] = nodes[n->a].var;
      } else if (n->kind == LENDLE_N_DECL) {
        F->def_var[e] = n->var;
      } else if (n->kind == LENDLE_N_COMPLIT && n->var >= 0) {
        F->def_var[e] = n->var;
      } else if ((n->kind == LENDLE_N_ICAST || (n->kind == LENDLE_N_UNARY && n->op == LENDLE_U_ADDR)) &&
                 n->a >= 0 && nodes[n->a].kind == LENDLE_N_COMPLIT && nodes[n->a].var >= 0) {
        F->gen_var[e] = nodes[n->a].var; // a compound literal is read
        F->gen_node[e] = el->node;
      }
    }
  }
}

// Reverse post-order of the blocks reachable from the entry.
lifetimes(r) static void compute_rpo(struct LT(fa, r) *F) {
  const struct lendle_fn *fn = F->fn;
  uint32_t nb = fn->nblocks;
  uint8_t *seen = arena_zalloc(F->A, nb + 1);
  int32_t *stk = arena_alloc(F->A, (nb + 1) * sizeof(int32_t));
  uint32_t *pos = arena_alloc(F->A, (nb + 1) * sizeof(uint32_t));
  struct LT(ivec, r) post = {NULL, 0, 0};
  ivec_reserve(F->A, &post, nb);
  uint32_t sp = 0;
  stk[sp] = fn->entry;
  pos[sp++] = 0;
  seen[fn->entry] = 1;
  while (sp) {
    int32_t b = stk[sp - 1];
    struct lendle_list succs = fn->blocks[b].succs;
    if (pos[sp - 1] < succs.n) {
      int32_t s = succs.v[pos[sp - 1]++];
      if (s >= 0 && !seen[s]) {
        seen[s] = 1;
        stk[sp] = s;
        pos[sp++] = 0;
      }
      continue;
    }
    post.v[post.n++] = b;
    sp--;
  }
  F->order.n = 0;
  ivec_reserve(F->A, &F->order, post.n);
  for (uint32_t i = post.n; i-- > 0;)
    F->order.v[F->order.n++] = post.v[i];
}

// Backward liveness to a fixpoint: a worklist seeded in post-order,
// revisiting a block's predecessors only when its live-in set changes.
lifetimes(r) static void compute_liveness(struct LT(fa, r) *F) {
  const struct lendle_fn *fn = F->fn;
  uint32_t nb = fn->nblocks, nw = F->nwords;
  F->live_in = arena_zalloc(F->A, ((size_t)nb * nw + 1) * sizeof(uint64_t));
  F->live_out = arena_zalloc(F->A, ((size_t)nb * nw + 1) * sizeof(uint64_t));
  uint64_t *in = arena_alloc(F->A, (nw + 1) * sizeof(uint64_t));
  uint64_t *out = arena_alloc(F->A, (nw + 1) * sizeof(uint64_t));
  // a deque of blocks: pop at the back, push at the front
  uint32_t cap = nb + 1;
  int32_t *dq = arena_alloc(F->A, cap * sizeof(int32_t));
  uint8_t *queued = arena_zalloc(F->A, nb + 1);
  uint32_t head = 0, count = 0;
  for (uint32_t i = 0; i < F->order.n; i++) {
    dq[(head + count) % cap] = F->order.v[i];
    count++;
    queued[F->order.v[i]] = 1;
  }
  bool first = true;
  while (count) {
    int32_t b = dq[(head + count - 1) % cap];
    count--;
    queued[b] = 0;
    memset(out, 0, nw * sizeof(uint64_t));
    struct lendle_list succs = fn->blocks[b].succs;
    for (uint32_t k = 0; k < succs.n; k++) {
      int32_t s = succs.v[k];
      if (s < 0)
        continue;
      const uint64_t *si = &F->live_in[(size_t)s * nw];
      for (uint32_t w = 0; w < nw; w++)
        out[w] |= si[w];
    }
    memcpy(in, out, nw * sizeof(uint64_t));
    for (uint32_t e = F->estart[b + 1]; e-- > F->estart[b];) {
      if (F->def_var[e] >= 0)
        bit_reset(in, (uint32_t)F->def_var[e]);
      if (F->gen_var[e] >= 0)
        bit_set(in, (uint32_t)F->gen_var[e]);
    }
    uint64_t *bi = &F->live_in[(size_t)b * nw];
    bool inChanged = first || memcmp(in, bi, nw * sizeof(uint64_t)) != 0;
    bool outChanged = memcmp(out, &F->live_out[(size_t)b * nw], nw * sizeof(uint64_t)) != 0;
    if (inChanged || outChanged) {
      first = false;
      memcpy(bi, in, nw * sizeof(uint64_t));
      memcpy(&F->live_out[(size_t)b * nw], out, nw * sizeof(uint64_t));
      if (inChanged) {
        struct lendle_list preds = fn->blocks[b].preds;
        for (uint32_t k = 0; k < preds.n; k++) {
          int32_t p = preds.v[k];
          if (p >= 0 && !queued[p]) {
            queued[p] = 1;
            head = (head + cap - 1) % cap;
            dq[head] = p;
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
  const struct lendle_node *nodes = F->nodes;
  F->bstamp++;
  F->queue.n = 0;
  int32_t b = F->cur_block;
  uint32_t from = F->cur_idx + 1;
  for (uint32_t q = 0;; q++) {
    bool killed = false;
    for (uint32_t e = F->estart[b] + from; e < F->estart[b + 1]; e++) {
      if (F->gen_var[e] == v)
        return nodes[F->gen_node[e]].loc;
      if (F->def_var[e] == v) {
        killed = true;
        break;
      }
    }
    if (!killed) {
      struct lendle_list succs = fn->blocks[b].succs;
      for (uint32_t k = 0; k < succs.n; k++) {
        int32_t s = succs.v[k];
        if (s >= 0 && F->block_stamp[s] != F->bstamp) {
          F->block_stamp[s] = F->bstamp;
          ivec_push(F->A, &F->queue, s);
        }
      }
    }
    if (q >= F->queue.n)
      return 0;
    b = F->queue.v[q];
    from = 0;
  }
}

// ---------------------------------------------------------------------------
// Loans in scope: loan -> a variable holding it that is live after the
// current element. Fills scope_loan/scope_var, sorted by loan.

lifetimes(r) static void scope_add(struct LT(fa, r) *F, const struct iset *s,
                                   int32_t v) {
  for (uint32_t i = 0; i < iset_size(s); i++) {
    int32_t l = s->v[i];
    if (F->loan_stamp[l] == F->stamp)
      continue;
    F->loan_stamp[l] = F->stamp;
    F->loan_var[l] = v;
    ivec_push(F->A, &F->scope_loan, l);
    ivec_push(F->A, &F->scope_var, v);
  }
}

// A ref(return) out-parameter of this function (what it points to counts
// as live to the end: the caller gets it).
lifetimes(r) static bool is_retout(const struct LT(fa, r) *F, int32_t v) {
  for (uint32_t i = 0; i < F->retout.n; i++)
    if (F->retout.v[i] == v)
      return true;
  return false;
}

// Which of variable v's loan sets in_scope leaves out (scope_skip): 1 its
// own (outer), 2 what it points to (inner).
lifetimes(r) static uint8_t scope_skipped(const struct LT(fa, r) *F, int32_t v) {
  uint8_t r = 0;
  for (uint32_t i = 0; i < F->scope_skip.n; i++)
    if (F->scope_skip.v[i] / 2 == v)
      r |= F->scope_skip.v[i] % 2 ? 2 : 3;
  return r;
}

lifetimes(r) static uint32_t in_scope(struct LT(fa, r) *F,
                                      const struct LT(state, r) *S) {
  double t0 = F->T->profile ? prof_now() : 0;
  F->scope_loan.n = F->scope_var.n = 0;
  if (!F->has_live_after && !iset_size(F->held) && !F->retout.n)
    return 0;
  if (F->nstamp < F->nloans) {
    uint32_t n = F->nloans * 2;
    F->loan_stamp = arena_zalloc(F->A, n * sizeof(uint32_t));
    F->loan_var = arena_zalloc(F->A, n * sizeof(int32_t));
    F->nstamp = n;
    F->stamp = 0;
  }
  F->stamp++;
  for (uint32_t w = 0; w < F->nwords && F->has_live_after; w++) {
    uint64_t bits = F->cur[w];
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
    int32_t v = F->retout.v[i];
    if (!(scope_skipped(F, v) & 2))
      scope_add(F, vm_get(&S->inner, v), v);
  }
  scope_add(F, F->held, -1);
  // sort by loan, stably (insertion sort for the usual short lists; a
  // merge sort for long ones: a struct with thousands of borrowed fields)
  uint32_t n = F->scope_loan.n;
  int32_t *L = F->scope_loan.v;
  int32_t *V = F->scope_var.v;
  if (n > 32 && F->nloans / 8 <= n) {
    // most loans are in scope: read them off in order
    uint32_t k = 0;
    for (uint32_t l = 0; l < F->nloans; l++)
      if (F->loan_stamp[l] == F->stamp) {
        L[k] = (int32_t)l;
        V[k++] = F->loan_var[l];
      }
    if (F->T->profile)
      prof_add(P_SCOPE, prof_now() - t0);
    return n;
  }
  if (n > 32) {
    if (F->nsort < n) {
      F->nsort = n * 2;
      F->sort_l = arena_alloc(F->A, F->nsort * sizeof(int32_t));
      F->sort_v = arena_alloc(F->A, F->nsort * sizeof(int32_t));
    }
    // (each pass merges runs of w from L into the scratch, then copies back)
    int32_t *b = F->sort_l, *bv = F->sort_v;
    for (uint32_t w = 1; w < n; w *= 2) {
      for (uint32_t lo = 0; lo < n; lo += 2 * w) {
        uint32_t mid = lo + w < n ? lo + w : n, hi = lo + 2 * w < n ? lo + 2 * w : n;
        uint32_t i = lo, j = mid, k = lo;
        while (i < mid || j < hi) {
          if (j >= hi || (i < mid && L[i] <= L[j])) {
            b[k] = L[i];
            bv[k++] = V[i++];
          } else {
            b[k] = L[j];
            bv[k++] = V[j++];
          }
        }
      }
      for (uint32_t i = 0; i < n; i++) {
        L[i] = b[i];
        V[i] = bv[i];
      }
    }
    if (F->T->profile)
      prof_add(P_SCOPE, prof_now() - t0);
    return n;
  }
  for (uint32_t i = 1; i < n; i++) {
    int32_t l = L[i], v = V[i];
    uint32_t j = i;
    while (j > 0 && L[j - 1] > l) {
      L[j] = L[j - 1];
      V[j] = V[j - 1];
      j--;
    }
    L[j] = l;
    V[j] = v;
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
    int32_t id = F->scope_loan.v[i];
    if (id == self_loan || iset_has(F->access_except, id))
      continue;
    struct loan L = F->loans[id];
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
    int32_t holder = F->scope_var.v[i];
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
    struct loan L = F->loans[ls->v[i]];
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
  for (int32_t q = self ? p : (p_depth(F, p) ? F->places[p].parent : -1); q >= 0;
       q = F->places[q].depth ? F->places[q].parent : -1) {
    struct ann a = place_ann(F, q);
    // (an array of owners is not itself a pointer; its elements are
    // untracked)
    if (!ann_own(&a) || a.is_array || F->places[q].loose)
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
  struct loan L = F->loans[l];
  return L.region >= 0 || (L.param >= 0 && L.lt == F->T->s_region);
}

// The region loans of s.
lifetimes(r) static const struct iset *ref(r) region_loans(const struct LT(fa, r) *F,
                                                           const struct iset *ref(r) s) {
  uint32_t m = 0;
  for (uint32_t i = 0; i < iset_size(s); i++)
    if (region_loan(F, s->v[i]))
      m++;
  if (m == iset_size(s))
    return s;
  if (!m)
    return NULL;
  struct iset *r = iset_new(F->A, m);
  m = 0;
  for (uint32_t i = 0; i < iset_size(s); i++)
    if (region_loan(F, s->v[i]))
      r->v[m++] = s->v[i];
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
  for (int32_t x = q; F->places[x].depth > 1; x = F->places[x].parent) {
    if (F->places[x].pk != PK_DEREF)
      continue;
    int32_t b = F->places[x].parent;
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
  sb_add(F->A, &b, d.id == CALLEE_FNPTR ? "function pointer" : F->tu->strs[d.id]);
  return b.s;
}

lifetimes(r) static const char *ref(r) callee_name(const struct LT(fa, r) *F, lendle_id c,
                                                   const char *ref(r) dflt) {
  if (c == CALLEE_FNPTR)
    return "function pointer";
  if (c < 0)
    return dflt;
  return F->tu->strs[c];
}

// Own fields of the struct P points to must be moved/freed/null before P
// is freed, and valid before P is moved.
// The owned fields of struct storage SP (record REC), and those of structs
// nested in it by value. Whether it reported.
// The state says something about a place below P.
lifetimes(r) static bool has_entries_below(struct LT(fa, r) *F, const struct LT(state, r) *S,
                                           int32_t p) {
  p = canon(F, S, p);
  if (!F->places[p].has_child)
    return false;
  uint32_t dp = p_depth(F, p);
  for (uint32_t i = 0; i < S->owned.n; i++) {
    int32_t q = ord_place(F, S->owned.v[i].ord);
    if (p_depth(F, q) > dp && is_prefix(F, p, q))
      return true;
  }
  return false;
}

lifetimes(r) static bool check_rec_fields(struct LT(fa, r) *F, const struct LT(state, r) *S,
                                          int32_t p, int32_t sp, lendle_id rec, bool freeing,
                                          lendle_loc loc, uint32_t depth) {
  const struct lendle_record *R = &F->tu->records[rec];
  if (!R->has_def || R->is_union || depth > FIELD_DEPTH)
    return false;
  for (uint32_t i = 0; i < R->fields.n; i++) {
    struct ann fa;
    int32_t fp = field_place(F, sp, R->fields.v[i], &fa);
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
  const struct lendle_var *vars = F->vars;
  lendle_id t = vars[v].type;
  if (t < 0 || F->tu->types[t].is_array)
    return false;
  lendle_id pt = F->tu->types[t].pointee;
  if (pt < 0)
    return false;
  struct ann pa = type_ann(F, pt);
  // void *: a callback's context; what it points to is typed again later
  return pa.is_ptr || (pa.rec >= 0 && !pa.is_array) || F->tu->types[pt].is_void;
}

// The one place a set of alias targets names, or -1.
static int32_t alias_one(const struct iset *ts) {
  return iset_size(ts) == 1 && ts->v[0] != ALIAS_UNKNOWN ? ts->v[0] : -1;
}

// P with its first k projections replaced by place T.
lifetimes(r) static int32_t rebase(struct LT(fa, r) *F, int32_t p, uint32_t k, int32_t t) {
  uint32_t n = p_depth(F, p);
  for (uint32_t j = k + 1; j <= n; j++) {
    int32_t q = p_prefix(F, p, j);
    t = place_child(F, t, F->places[q].pk, F->places[q].field);
  }
  return t;
}

// Whether S->alias has entries for places other than variables (a field
// or an element holding a pointer; place ids past the variables').
lifetimes(r) static bool alias_deep(const struct LT(fa, r) *F, const struct LT(state, r) *S) {
  return S->alias.n && S->alias.v[S->alias.n - 1].var >= (int32_t)F->fn->nvars;
}

// P (whose projection k is a deref of the pointer place before it, which
// has alias targets ts) with that pointer replaced by each target.
lifetimes(r) static const struct iset *ref(r) rebase_targets(struct LT(fa, r) *F, int32_t p, uint32_t k,
                                                             const struct iset *ref(r) ts) {
  struct ann pa = place_ann(F, p_prefix(F, p, k + 1));
  const struct iset *r = NULL;
  for (uint32_t i = 0; i < iset_size(ts); i++) {
    int32_t t = ts->v[i];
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
  for (int32_t q = p; F->places[q].depth > 0; q = F->places[q].parent) {
    if (F->places[q].pk != PK_DEREF)
      continue;
    int32_t b = F->places[q].parent;
    const struct iset *ts = vm_get(&S->alias, b);
    if (iset_size(ts)) {
      key = b;
      kk = F->places[b].depth;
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
  if (q >= 0 && v->derived && !F->places[q].many)
    q = -1;
  if (q < 0)
    return iset_one(F->A, ALIAS_UNKNOWN); // a call result, arithmetic, ...
  // memory behind a raw pointer has no state: a borrow made of it (in
  // unsafe code) is its own place from then on, as one made of the raw
  // value is (h80)
  if (F->places[q].rawd)
    return iset_one(F->A, ALIAS_UNKNOWN);
  const struct iset *as = aliases(F, S, q);
  int32_t one = alias_one(as);
  return iset_one(F->A, one >= 0 ? one : q);
}

// What variable `self` points to after it is given v. Places through
// self's old value are gone with it, and paths are kept short and sets
// small, so a cursor walking a list (n = n->next) or a tree with many
// children doesn't grow new places or sets per iteration.
lifetimes(r) static const struct iset *ref(r) alias_cap(const struct LT(fa, r) *F,
                                                        const struct iset *ref(r) ts, int32_t self) {
  uint32_t n = iset_size(ts), keep = 0;
  for (uint32_t i = 0; i < n; i++)
    if (ts->v[i] >= ALIAS_NULL || (p_root(F, ts->v[i]) != self && p_depth(F, ts->v[i]) <= ALIAS_DEPTH))
      keep++;
  if (keep == n && n <= ALIAS_MAX)
    return ts;
  if (keep > ALIAS_MAX)
    return iset_one(F->A, ALIAS_UNKNOWN);
  const struct iset *r = iset_one(F->A, ALIAS_UNKNOWN);
  for (uint32_t i = 0; i < n; i++)
    if (ts->v[i] < ALIAS_NULL && p_root(F, ts->v[i]) != self && p_depth(F, ts->v[i]) <= ALIAS_DEPTH)
      r = iset_add(F->A, r, ts->v[i]);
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
  if (F->places[p].pk == PK_ROOT)
    return tracks_alias(F, p);
  if (F->places[p].loose)
    return false;
  // (a union member shares its storage with the others, which a store
  // to one of them changes behind its back)
  for (int32_t q = p; F->places[q].depth > 0; q = F->places[q].parent)
    if (F->places[q].pk == PK_FIELD && F->tu->fields[F->places[q].field].rec >= 0 &&
        F->tu->records[F->tu->fields[F->places[q].field].rec].is_union)
      return false;
  lendle_id t = F->places[p].type;
  if (t < 0 || !F->tu->types[t].is_ptr || F->tu->types[t].is_array || F->tu->types[t].fn_ptr)
    return false;
  struct ann a = place_ann(F, p);
  if (ann_own(&a))
    return false;
  lendle_id pt = F->tu->types[t].pointee;
  if (pt < 0)
    return false;
  struct ann pa = type_ann(F, pt);
  return pa.is_ptr || (pa.rec >= 0 && !pa.is_array) || F->tu->types[pt].is_void;
}

// An element of an array of more than one: one place stands for every
// element, so what is known about it only grows.
lifetimes(r) static bool summary_place(const struct LT(fa, r) *F, int32_t p) {
  return F->places[p].many;
}

// Place P (after canon) names one storage location: every pointer on its
// path owns what it points to (it is the only way there), or is a
// parameter the body hasn't pointed elsewhere (what callers pass don't
// overlap, as in Rust).
lifetimes(r) static bool precise_key(struct LT(fa, r) *F, const struct LT(state, r) *S, int32_t p) {
  if (F->places[p].loose)
    return false;
  for (int32_t q = p; F->places[q].depth > 0; q = F->places[q].parent) {
    if (F->places[q].pk != PK_DEREF)
      continue;
    int32_t b = F->places[q].parent;
    struct ann ba = place_ann(F, b);
    if (ann_own(&ba))
      continue;
    if (F->places[b].pk == PK_ROOT && is_param(F, b) && !vm_get(&S->alias, b))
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
    int32_t q = S->alias.v[i].var;
    if (q >= (int32_t)F->fn->nvars &&
        (pk == PK_ROOT || (F->places[q].pk == pk && (pk != PK_FIELD || F->places[q].field == f))))
      continue;
    S->alias.v[k++] = S->alias.v[i];
  }
  S->alias.n = k;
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
    alias_forget_like(F, S, F->places[c].pk, F->places[c].field);
}

// Memory of type T, which a callee can reach (and write, if `wr`): mark
// what it can write (wr_rec, wr_slot), or wr_top for anything (a void *).
lifetimes(r) static void reach_type(struct LT(fa, r) *F, lendle_id t, bool wr, uint32_t depth) {
  if (t < 0 || F->wr_top || depth > 8)
    return;
  uint32_t *seen = &F->wr_seen[2 * (uint32_t)t + (wr ? 1 : 0)];
  if (*seen == F->wstamp)
    return;
  *seen = F->wstamp;
  const struct lendle_type *ty = &F->tu->types[t];
  if (ty->is_array) {
    reach_type(F, ty->pointee, wr, depth + 1);
    return;
  }
  if (ty->is_ptr) {
    if (ty->fn_ptr || ty->pointee < 0)
      return;
    const struct lendle_type *pt = &F->tu->types[ty->pointee];
    if (wr)
      F->wr_slot[pt->rec >= 0 && !pt->is_ptr && !pt->is_array ? (uint32_t)pt->rec : F->tu->nrecords] =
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
    F->wr_rec[ty->rec] = F->wstamp;
  const struct lendle_record *rd = &F->tu->records[ty->rec];
  for (uint32_t i = 0; i < rd->fields.n; i++)
    reach_type(F, F->tu->fields[rd->fields.v[i]].type, wr, depth + 1);
}

// Whether a callee marked by reach_type can write pointer place K.
lifetimes(r) static bool reach_writes(const struct LT(fa, r) *F, int32_t k) {
  if (F->wr_top)
    return true;
  lendle_id t = F->places[k].type;
  if (t >= 0 && F->tu->types[t].is_ptr && F->tu->types[t].pointee >= 0) {
    const struct lendle_type *pt = &F->tu->types[F->tu->types[t].pointee];
    uint32_t slot = pt->rec >= 0 && !pt->is_ptr && !pt->is_array ? (uint32_t)pt->rec : F->tu->nrecords;
    if (F->wr_slot[slot] == F->wstamp)
      return true;
  }
  int32_t q = k;
  while (F->places[q].depth > 0 && F->places[q].pk == PK_INDEX)
    q = F->places[q].parent;
  if (F->places[q].depth > 0 && F->places[q].pk == PK_FIELD && F->places[q].field >= 0) {
    lendle_id rec = F->tu->fields[F->places[q].field].rec;
    if (rec >= 0 && F->wr_rec[rec] == F->wstamp)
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
  if (!alias_deep(F, S) || (n->sig >= 0 && F->tu->sigs[n->sig].system))
    return;
  F->wstamp++;
  F->wr_top = false;
  const struct lendle_sig *ts = n->sig >= 0 ? &F->tu->sigs[n->sig] : NULL;
  for (uint32_t i = 0; i < n->list.n / 2; i++) {
    int32_t arg = n->list.v[2 * i];
    lendle_id t = ts && i < ts->params.n ? ts->params.v[i] : F->nodes[arg].type;
    reach_type(F, t, false, 0);
    // (a void * parameter given a typed pointer: the argument's type says
    // more, but the callee may cast it to anything)
  }
  uint32_t k = 0;
  for (uint32_t i = 0; i < S->alias.n; i++) {
    int32_t q = S->alias.v[i].var;
    if (q >= (int32_t)F->fn->nvars && (p_has_deref(F, q) || F->escaped[p_root(F, q)]) &&
        reach_writes(F, q))
      continue;
    S->alias.v[k++] = S->alias.v[i];
  }
  S->alias.n = k;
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
    alias_forget_like(F, S, F->places[c].pk, F->places[c].field);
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
  if (!alias_deep(F, S) || src == dst || !F->places[src].has_child)
    return;
  int32_t cd = canon(F, S, dst), cs = canon(F, S, src);
  if (!precise_key(F, S, cd) || overlap(F, cs, cd))
    return;
  uint32_t ds = p_depth(F, cs), m = 0;
  int32_t *keys = arena_alloc(F->A, S->alias.n * sizeof(int32_t));
  const struct iset *ref(r) *mut(r) sets = arena_alloc(F->A, S->alias.n * sizeof(const struct iset *));
  for (uint32_t i = 0; i < S->alias.n; i++) {
    int32_t q = S->alias.v[i].var;
    if (q < (int32_t)F->fn->nvars || p_depth(F, q) <= ds || !is_prefix(F, cs, q))
      continue;
    bool direct = true; // in the struct itself, not behind a pointer in it
    for (int32_t x = q; F->places[x].depth > ds; x = F->places[x].parent)
      if (F->places[x].pk == PK_DEREF)
        direct = false;
    int32_t d = direct ? rebase(F, q, ds, cd) : -1;
    if (d >= 0 && !summary_place(F, d)) {
      keys[m] = d;
      sets[m++] = S->alias.v[i].s;
    }
  }
  for (uint32_t i = 0; i < m; i++) {
    via_changed(F, S, keys[i]);
    vm_set(F->A, &S->alias, keys[i], sets[i]);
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
  for (int32_t q = op; F->places[q].depth > 0; q = F->places[q].parent) {
    if (F->places[q].pk != PK_DEREF)
      continue;
    int32_t b = F->places[q].parent;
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
    struct ownent o = S->owned.v[i];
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
  if (F->places[p].rawd)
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
      int32_t op = ord_place(F, S->owned.v[i].ord);
      if (op != p && (op == q || op == t) && (S->owned.v[i].bits & (MOVED | FREED))) {
        S->owned.v[i].via = p;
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
  const struct lendle_record *R = &F->tu->records[rec];
  if (!R->has_def || R->is_union || depth > FIELD_DEPTH)
    return;
  for (uint32_t i = 0; i < R->fields.n; i++) {
    int32_t f = R->fields.v[i];
    struct ann fa = type_ann(F, F->tu->fields[f].type);
    int32_t s2 = src >= 0 ? p_field(F, src, f) : -1;
    int32_t d2 = dst >= 0 ? p_field(F, dst, f) : -1;
    // an array field: its one element, if it has one (else its elements
    // aren't tracked: struct place, loose)
    if (fa.is_array && !fa.is_ptr) {
      int32_t si = s2 >= 0 ? p_index(F, s2) : -1, di = d2 >= 0 ? p_index(F, d2) : -1;
      if ((si >= 0 && F->places[si].loose) || (di >= 0 && F->places[di].loose))
        continue;
      if (si < 0 && di < 0)
        continue;
      s2 = si;
      d2 = di;
      fa = type_ann(F, F->places[si >= 0 ? si : di].type);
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
    const struct lendle_node *nodes = F->nodes;
    int32_t arms[2] = {v->arm_a, v->arm_b};
    for (int k = 0; k < 2; k++) {
      struct LT(absval, r) x = val(F, arms[k]);
      if (nodes[arms[k]].flags & LENDLE_F_NPC)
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
    int32_t op = ord_place(F, S->owned.v[i].ord);
    uint8_t b = S->owned.v[i].bits;
    if (op == q || !(b & (MOVED | FREED)) || !is_prefix(F, q, op) || F->places[op].loose)
      continue;
    if (err(F, loc, LENDLE_D_BorrowPartial, 2, place_name(F, shown), place_name(F, op)))
      note(F, S->owned.v[i].where, (b & FREED) ? LENDLE_N_FreedHere : LENDLE_N_MovedHere, 0, NULL);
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
        if (as->v[i] != ALIAS_UNKNOWN)
          borrow_partial(F, S, as->v[i], q, loc);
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
lifetimes(r) static const struct iset *ref(r) flow_borrow(struct LT(fa, r) *F,
                                                          struct LT(state, r) *S,
                                                          const struct LT(absval, r) *v,
                                                          bool mut_dest, int32_t site, lendle_loc loc,
                                                          struct LT(ivec, r) *created) {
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

static bool lt_in(const lendle_id *allowed, uint32_t n, lendle_id l) {
  for (uint32_t i = 0; i < n; i++)
    if (allowed[i] == l)
      return true;
  return false;
}

// This function's implicit 'region outlives one of these lifetimes (see
// r_out): region memory may leave under it.
lifetimes(r) static bool region_outlives_any(const struct LT(fa, r) *F, const lendle_id *allowed,
                                             uint32_t nallowed) {
  for (uint32_t i = 0; i < nallowed; i++)
    for (uint32_t k = 0; k < F->r_out.n; k++)
      if (allowed[i] == F->r_out.v[k])
        return true;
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
enum { ESC_STORE, ESC_RETURN, ESC_STATIC, ESC_REGION, ESC_REGION_OUT, ESC_OUT };

lifetimes(r) static bool arena_param(struct LT(fa, r) *F, const struct LT(sig, r) *s, int32_t i);

// The arena parameter that a loan in LS borrows memory inside of (a place
// reached through it), or -1.
lifetimes(r) static int32_t arena_interior(struct LT(fa, r) *F, const struct iset *ls) {
  for (uint32_t i = 0; i < iset_size(ls); i++) {
    struct loan L = F->loans[ls->v[i]];
    if (L.place < 0 || p_depth(F, L.place) == 0 || p_proj(F, L.place, 0) != PK_DEREF)
      continue;
    int32_t root = p_root(F, L.place);
    if (is_param(F, root) && arena_param(F, F->self, F->vars[root].param))
      return root;
  }
  return -1;
}

lifetimes(r) static void check_escape(struct LT(fa, r) *F, const struct iset *ls,
                                      const lendle_id *allowed, uint32_t nallowed,
                                      lendle_loc loc, int how) {
  // ESC_REGION_OUT: a 'region place the caller can see (through a
  // parameter, or a global), which a region opened here can't fill
  bool out = how == ESC_REGION_OUT;
  if (out)
    how = ESC_REGION;
  // ESC_OUT: *out = x, through an out-parameter T *ref(a) *out
  bool outp = how == ESC_OUT;
  if (outp)
    how = ESC_STORE;
  bool ret = how == ESC_RETURN, st = how == ESC_STATIC, rg = how == ESC_REGION;
  int kLocal = ret ? LENDLE_D_ReturnLocal : st ? LENDLE_D_StaticLocal : rg ? LENDLE_D_RegionNeedLocal : LENDLE_D_StoreLocal;
  int kOwned = ret ? LENDLE_D_ReturnOwnedLocal : st ? LENDLE_D_StaticOwned : rg ? LENDLE_D_RegionNeedOwned : LENDLE_D_StoreOwnedLocal;
  int kLt = ret ? LENDLE_D_ReturnLtMismatch : st ? LENDLE_D_StaticLt : rg ? LENDLE_D_RegionNeedLt
            : outp ? LENDLE_D_StoreOutLt : LENDLE_D_StoreLtMismatch;
  int kRegion = ret ? LENDLE_D_ReturnRegion : st ? LENDLE_D_StaticRegion : LENDLE_D_StoreRegion;
  lendle_id s_static = F->T->s_static;
  lendle_id first = nallowed ? allowed[0] : LT_FAILED;
  const struct LT(sig, r) *self = F->self;
  // under 'return, an owned result's: a borrow of memory an owner here
  // owns is checked at each return instead (it must be what is returned:
  // check_retout)
  bool defer = ann_own(&self->ret) && lt_in(allowed, nallowed, F->T->s_return);
  for (uint32_t i = 0; i < iset_size(ls); i++) {
    struct loan L = F->loans[ls->v[i]];
    if (L.region >= 0) {
      if (rg && !out)
        continue; // a region opened here, in a place of this function: fine
      err(F, loc, rg ? LENDLE_D_StoreRegion : kRegion, 0, NULL, NULL);
      return;
    }
    if (L.param == VA_LOAN) {
      if (err(F, loc, kLt, 2, lt_name(F->T, L.lt), lt_name(F->T, first)))
        note(F, L.loc, LENDLE_N_Info, 1,
             "a pointer read with va_arg is only borrowed for the call: pass it as a named "
             "parameter with a lifetime to keep it");
      return;
    }
    if (L.param >= 0) {
      if (L.lt != s_static && !lt_in(allowed, nallowed, L.lt) &&
          !(L.lt == F->T->s_region && region_outlives_any(F, allowed, nallowed))) {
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
        const struct lendle_var *vars = F->vars;
        uint32_t pi = (uint32_t)vars[root].param;
        if (pi < self->np && self->plt[pi] != s_static &&
            !lt_in(allowed, nallowed, self->plt[pi])) {
          lt_mismatch(F, loc, kLt, self->plt[pi], first);
          return;
        }
        continue;
      }
      if (viaDeref && ann_own(&ra)) {
        err(F, loc, kOwned, 1, var_name(F, root), NULL);
        return;
      }
    }
    if (viaDeref && ann_borrow(&ra))
      continue; // its own loans are in the set too
    if (viaDeref && ann_own(&ra)) {
      err(F, loc, kOwned, 1, var_name(F, root), NULL);
      return;
    }
    if (viaDeref)
      continue;
    if (err(F, loc, kLocal, 1, place_name(F, L.place), NULL)) {
      const struct lendle_var *vars = F->vars;
      note(F, vars[root].loc, LENDLE_N_DeclaredHere, 1, var_name(F, root));
    }
    return;
  }
}

lifetimes(r) static void check_return_loans(struct LT(fa, r) *F, const struct iset *ls,
                                            const lendle_id *allowed, uint32_t nallowed,
                                            lendle_loc loc, bool ret) {
  check_escape(F, ls, allowed, nallowed, loc, ret ? ESC_RETURN : ESC_STORE);
}

// A borrow given to a ref(static) parameter, field or variable must live
// forever: a string literal, a global, or a 'static borrow passed in.
lifetimes(r) static void check_static(struct LT(fa, r) *F, const struct iset *ls, lendle_loc loc) {
  lendle_id s_static = F->T->s_static;
  check_escape(F, ls, &s_static, 1, loc, ESC_STATIC);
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
  check_escape(F, ls, &s_region, 1, loc, visible ? ESC_REGION_OUT : ESC_REGION);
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
      arena_param(F, F->self, F->vars[p_root(F, v->place)].param)) {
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
    if (s->rargs.v[j] == F->T->s_region)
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
  const struct ann *a = &s->params[i];
  return ann_borrow(a) && s->plt[i] == F->T->s_region && a->rec >= 0 && !a->is_array &&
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
  const struct lendle_record *R = &F->tu->records[rec];
  if (!R->has_def || depth > FIELD_DEPTH)
    return false;
  for (uint32_t i = 0; i < R->fields.n; i++) {
    struct ann fa = type_ann(F, F->tu->fields[R->fields.v[i]].type);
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
    struct loan L = F->loans[ls->v[i]];
    if (L.place < 0)
      continue;
    struct ann la = place_ann(F, L.place);
    if (!la.is_ptr && !la.is_array && la.rec >= 0 && !rec_reaches_region(F, la.rec))
      out = iset_add(F->A, out, ls->v[i]);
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
    if (F->loans[s->v[i]].param == BASE_REGION) {
      out = NULL;
      for (uint32_t k = 0; k < iset_size(s); k++)
        if (F->loans[s->v[k]].param != BASE_REGION)
          out = iset_add(F->A, out, s->v[k]);
      break;
    }
  return out;
}

// s without parameter v's region placeholder.
lifetimes(r) static const struct iset *ref(r) drop_placeholder(const struct LT(fa, r) *F,
                                                               const struct iset *ref(r) s,
                                                               int32_t v) {
  for (uint32_t i = 0; i < iset_size(s); i++) {
    struct loan L = F->loans[s->v[i]];
    if (L.param == v && L.lt == F->T->s_region) {
      if (iset_size(s) == 1)
        return NULL;
      struct iset *r = iset_new(F->A, iset_size(s) - 1);
      uint32_t m = 0;
      for (uint32_t k = 0; k < iset_size(s); k++)
        if (k != i)
          r->v[m++] = s->v[k];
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
  if (!ann_borrow(a) || F->places[p].pk != PK_FIELD)
    return all;
  int32_t f = F->places[p].field;
  struct lendle_list declared = F->tu->records[F->tu->fields[f].rec].lts;
  uint32_t k = 0;
  while (k < declared.n && declared.v[k] != a->lt)
    k++;
  if (k == declared.n)
    return all;
  struct ann inst = place_ann(F, p_prefix(F, p, n - 1));
  if (k >= inst.args.n || inst.args.v[k] == F->T->s_under)
    return all;
  lendle_id want = inst.args.v[k];
  uint32_t m = 0;
  for (uint32_t i = 0; i < iset_size(all); i++) {
    struct loan L = F->loans[all->v[i]];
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
    struct loan L = F->loans[all->v[i]];
    if (L.param < 0 || L.lt == want)
      r->v[m++] = all->v[i];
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
  const struct lendle_var *vars = F->vars;
  if (vars[root].param < 0 || !is_borrow_var(F, root))
    return;
  uint32_t i = (uint32_t)vars[root].param;
  const struct LT(sig, r) *self = F->self;
  if (i >= self->np)
    return;
  const struct iset *ls = iset_union(F->A, outer, v->inner);
  // *out = x, out a T *ref(a) *out (or an unannotated T ** with its own
  // elided lifetime): x must live for a, as with Rust's &mut &'a T.
  // ('static and 'region are checked by the caller, check_lt_dest.)
  lendle_id il = self->ilt[i];
  if (n == 1 && a->is_ptr && !a->fn_ptr && il != LT_NONE && il != F->T->s_static &&
      il != F->T->s_region && (ann_borrow(a) || a->kind == LENDLE_PK_NONE)) {
    check_escape(F, outer, &il, 1, loc, ESC_OUT);
    // (what the struct it points to holds: struct LT(view, a) *ref(b) *out)
    if (a->rec >= 0 && self->pargs[i].n)
      check_return_loans(F, v->inner, self->pargs[i].v, self->pargs[i].n, loc, false);
    return;
  }
  if (p_proj(F, p, 0) != PK_DEREF)
    return;
  if (n == 1) {
    // *out = owner, out a struct LT(view, a) *own *out: what the struct
    // holds must have the caller's lifetimes
    if (ann_own(a) && a->rec >= 0 && self->pargs[i].n) {
      check_return_loans(F, v->inner, self->pargs[i].v, self->pargs[i].n, loc, false);
      return;
    }
    // *out = a struct value (struct LT(view, a) *out): what it borrows
    // must have the lifetimes the caller's struct has
    if (a->rec >= 0 && !a->is_ptr && !a->is_array && self->pargs[i].n) {
      check_return_loans(F, ls, self->pargs[i].v, self->pargs[i].n, loc, false);
      return;
    }
    if (!a->is_ptr || a->kind != LENDLE_PK_NONE || a->fn_ptr)
      return;
    const struct iset *locals = NULL;
    for (uint32_t k = 0; k < iset_size(ls); k++) {
      struct loan L = F->loans[ls->v[k]];
      if (L.param < 0 && L.region < 0 && L.place >= 0 && !is_param(F, p_root(F, L.place)) &&
          !p_has_deref(F, L.place))
        locals = iset_add(F->A, locals, ls->v[k]);
    }
    check_return_loans(F, locals, NULL, 0, loc, false);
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
    if (F->places[fp].pk == PK_INDEX)
      continue; // an element has its array's lifetimes
    struct lendle_list declared = F->tu->records[F->tu->fields[F->places[fp].field].rec].lts;
    uint32_t k = 0;
    while (k < declared.n && declared.v[k] != lt)
      k++;
    if (k == declared.n)
      return;
    if (d == base + 1) {
      if (k >= self->pargs[i].n)
        return;
      lendle_id allowed = self->pargs[i].v[k];
      check_return_loans(F, ls, &allowed, 1, loc, false);
      return;
    }
    struct ann inst = place_ann(F, p_prefix(F, p, d - 1));
    if (k >= inst.args.n)
      return;
    lt = inst.args.v[k];
  }
}

// s without the loans of places reached through variable v's value.
lifetimes(r) static const struct iset *ref(r) kill_through(const struct LT(fa, r) *F,
                                                           const struct iset *ref(r) s, int32_t v) {
  uint32_t n = iset_size(s), keep = 0;
  const int32_t *lroot = F->lroot;
  for (uint32_t i = 0; i < n; i++)
    if (lroot[s->v[i]] != v)
      keep++;
  if (keep == n)
    return s;
  if (!keep)
    return NULL;
  struct iset *r = iset_new(F->A, keep);
  keep = 0;
  for (uint32_t i = 0; i < n; i++)
    if (lroot[s->v[i]] != v)
      r->v[keep++] = s->v[i];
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
    if (F->holders_all[v]) {
      for (uint32_t i = 0; i < vm->n; i++)
        vm->v[i].s = kill_through(F, vm->v[i].s, v);
      continue;
    }
    for (uint32_t k = 0; k < F->holders[v].n; k++) {
      int32_t d = F->holders[v].v[k];
      const struct iset *ls = vm_get(vm, d);
      if (iset_size(ls))
        vm_set(F->A, vm, d, kill_through(F, ls, v));
    }
  }
}

// Place p is memory the caller can see: reached through a parameter's
// pointer (directly, or through a local alias of it).
lifetimes(r) static bool visible_place(struct LT(fa, r) *F, const struct LT(state, r) *S, int32_t p) {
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
    if (F->loans[ls->v[i]].place >= 0 && p_root(F, F->loans[ls->v[i]].place) == root)
      k++;
  if (!k)
    return ls;
  struct iset *out = iset_new(F->A, n - k);
  uint32_t j = 0;
  for (uint32_t i = 0; i < n; i++)
    if (!(F->loans[ls->v[i]].place >= 0 && p_root(F, F->loans[ls->v[i]].place) == root))
      out->v[j++] = ls->v[i];
  return out;
}

// Store a value into place P (already checked).
// A loan that reaches the caller: a parameter's, or of memory behind one.
lifetimes(r) static bool caller_loan(const struct LT(fa, r) *F, int32_t l) {
  struct loan L = F->loans[l];
  return L.param >= 0 || (L.place >= 0 && is_param(F, p_root(F, L.place)) && p_has_deref(F, L.place));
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
    lendle_id t = F->vars[root].type;
    const struct lendle_type *ty = t >= 0 ? &F->tu->types[t] : NULL;
    if (!ty || !ty->is_ptr || ty->pointee < 0 || !F->tu->types[ty->pointee].is_void)
      return;
    visible = true;
  } else {
    if (alias_one(aliases(F, S, p)) >= 0 || visible_place(F, S, p))
      return; // known exactly: checked where it leads
    const struct iset *hl = vm_get(k == 0 ? &S->outer : &S->inner, root);
    for (uint32_t i = 0; i < iset_size(hl) && !visible; i++)
      visible = caller_loan(F, hl->v[i]);
  }
  if (!visible)
    return;
  const struct iset *mine = NULL;
  for (uint32_t i = 0; i < iset_size(ls); i++) {
    struct loan L = F->loans[ls->v[i]];
    if (L.param < 0 && !(L.place >= 0 && is_param(F, p_root(F, L.place))) &&
        !(plain && (L.region >= 0 || L.place < 0 || p_has_deref(F, L.place))))
      mine = iset_add(F->A, mine, ls->v[i]);
  }
  check_escape(F, mine, NULL, 0, loc, ESC_STORE);
}

// The lifetime field place P's declared lifetime LT stands for, through
// the struct types that contain it (w->v.p, v a struct LT(view, a) in a
// struct LT(wrap, static)): the type arguments of the struct reached.
lifetimes(r) static lendle_id mapped_field_lt(struct LT(fa, r) *F, int32_t p, lendle_id lt) {
  for (int32_t q = p; q >= 0 && F->places[q].depth > 0; q = F->places[q].parent) {
    if (F->places[q].pk == PK_INDEX)
      continue;
    if (F->places[q].pk != PK_FIELD || F->places[q].field < 0)
      return lt;
    struct lendle_list declared = F->tu->records[F->tu->fields[F->places[q].field].rec].lts;
    uint32_t k = 0;
    while (k < declared.n && declared.v[k] != lt)
      k++;
    if (k == declared.n)
      return lt;
    struct ann inst = place_ann(F, F->places[q].parent);
    if (k >= inst.args.n)
      return lt;
    lt = inst.args.v[k];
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
    struct ownent o = S->owned.v[i];
    if (o.via != p || !(o.bits & (MOVED | FREED)) || ord_place(F, o.ord) == p)
      continue;
    // (an element of many: refilled as by any store into it, set_own1)
    S->owned.v[i].bits = F->places[ord_place(F, o.ord)].loose
                             ? (uint8_t)((o.bits & ~(MOVED | FREED | UNINIT)) | nb)
                             : (uint8_t)((o.bits & VALID) | nb);
    S->owned.v[i].where = 0;
    S->owned.v[i].via = -1;
  }
}

// Pointer variable v changed (re-pointed, or gone): what was moved out
// through it is no longer put back through it.
lifetimes(r) static void via_forget(struct LT(fa, r) *F, struct LT(state, r) *S, int32_t v) {
  if (!F->any_via)
    return;
  for (uint32_t i = 0; i < S->owned.n; i++)
    if (S->owned.v[i].via >= 0 && p_root(F, S->owned.v[i].via) == v)
      S->owned.v[i].via = -1;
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
  if (F->places[p].rawd) {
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
    if (F->deref_loans[root]) {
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
    if (v->status && !F->vars[root].addr_taken &&
        (F->stvar[root] || iset_size(v->status) != 1 || !is_konst(v->status->v[0])))
      vm_set(F->A, &S->status, root, v->status);
    else
      vm_erase(&S->status, root);
    if (v->okc && !F->vars[root].addr_taken)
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
    if (p == p_deref(F, root) && a->is_ptr && is_retout(F, root) && !F->repointed[root]) {
      const struct iset *old = vm_get(&S->inner, root), *keep = iset_union(F->A, outer, v->inner);
      for (uint32_t k = 0; k < iset_size(old); k++)
        if (F->loans[old->v[k]].param == root)
          keep = iset_add(F->A, keep, old->v[k]);
      lset(F, &S->inner, root, keep);
    } else {
      lunion(F, &S->inner, root, outer);
      lunion(F, &S->inner, root, v->inner);
    }
    // a borrow stored through a local alias lives in what it points to
    const struct iset *as = aliases(F, S, p);
    for (uint32_t i = 0; i < iset_size(as); i++) {
      int32_t t = as->v[i];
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
        struct loan L = F->loans[ls->v[i]];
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
  const struct lendle_node *nodes = F->nodes;
  const struct lendle_node *n = &nodes[e];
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
    if (b.own_temp && nodes[sub].kind == LENDLE_N_MEMBER) {
      v.own_temp = true; // f().owned_field
      v.callee = b.callee;
      v.untracked = UT_NONE;
    }
    // an owned or unannotated pointer read out of temporary storage
    // points into what the storage's base borrows (cself(b)->data)
    if (a.is_ptr && !ann_borrow(&a) && storage_node(&nodes[sub]))
      v.outer = iset_union(F->A, v.outer, b.outer);
    if (!a.is_ptr && a.rec < 0 && !a.is_array)
      v.outer = NULL;
    if (ann_raw(&a) && !a.is_array) {
      v.outer = v.inner = NULL; // (a raw pointer carries no loan)
      v.rawp = true;
    }
    return v;
  }
  bool free_arg = n->free_sig >= 0 && (F->sigs[n->free_sig].builtin == B_FREE ||
                                       F->sigs[n->free_sig].builtin == B_REALLOC);
  own_use(F, S, p, n->loc, true, free_arg);
  // A pointer is read to be dereferenced, moved or borrowed from; the
  // consumer checks that deeper access, so the read itself is shallow.
  access(F, S, p, (n->flags & LENDLE_F_DEREF_BASE) || a.is_ptr ? A_READSHALLOW : A_READ, n->loc, -1);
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
      v.okc = (uint8_t)ok->v[0];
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
        p_proj(F, p, 0) == PK_DEREF && arena_param(F, F->self, F->vars[root].param))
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
  struct loan R = F->loans[rl];
  int32_t nl = mk_loan(F, -0x100000 - rl, R.loc, p_deref(F, p), R.mut);
  for (int m = 0; m < 2; m++) {
    struct LT(vmap, r) *vm = m ? &S->inner : &S->outer;
    for (uint32_t k = 0; k < vm->n; k++) {
      const struct iset *ls = vm->v[k].s;
      if (!iset_has(ls, rl))
        continue;
      const struct iset *out = iset_one(F->A, nl);
      for (uint32_t j = 0; j < iset_size(ls); j++)
        if (ls->v[j] != rl)
          out = iset_add(F->A, out, ls->v[j]);
      note_holders(F, vm->v[k].var, out);
      vm->v[k].s = out;
    }
  }
}

lifetimes(r) static struct LT(absval, r) assign(struct LT(fa, r) *F,
                                                struct LT(state, r) *S, int32_t e) {
  const struct lendle_node *nodes = F->nodes;
  const struct lendle_node *n = &nodes[e];
  struct LT(absval, r) v = val(F, n->b);
  int32_t p = place_of(F, S, n->a);
  if (p < 0) {
    // *(char *)memchr(s, c, n) = x, strchr(s, c)[0] = x with s shared
    const struct lendle_node *t = &nodes[n->a];
    if (F->reporting && storage_node(t) && !(t->kind == LENDLE_N_MEMBER && t->op == 0) &&
        shared_source(F, t->a)) {
      int32_t c = t->a;
      while (c >= 0 && nodes[c].kind != LENDLE_N_CALL &&
             (nodes[c].kind == LENDLE_N_ICAST || nodes[c].kind == LENDLE_N_ECAST ||
              nodes[c].kind == LENDLE_N_FULL || nodes[c].kind == LENDLE_N_BINARY))
        c = nodes[c].a;
      struct LT(sbuf, r) b = {NULL, 0, 0};
      sb_add(F->A, &b, "*");
      sb_add(F->A, &b, c >= 0 && nodes[c].kind == LENDLE_N_CALL && nodes[c].sig >= 0
                           ? F->tu->strs[F->sigs[nodes[c].sig].name]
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
      lendle_id *allowed = arena_alloc(F->A, (iset_size(bv.inner) + 1) * sizeof(lendle_id));
      uint32_t na = 0;
      for (uint32_t k = 0; k < iset_size(bv.inner); k++) {
        struct loan L = F->loans[bv.inner->v[k]];
        if (L.param >= 0 && L.lt != F->T->s_static && L.lt != F->T->s_region &&
            !lt_in(allowed, na, L.lt))
          allowed[na++] = L.lt;
      }
      if (na) {
        struct ann da = node_ann(F, n->a);
        const struct iset *ls =
            da.is_ptr ? flow_borrow(F, S, &v, da.kind == LENDLE_PK_MUT, e, n->loc, NULL) : v.outer;
        check_return_loans(F, iset_union(F->A, ls, v.inner), allowed, na, n->loc, false);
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
  const struct lendle_node *nodes = F->nodes;
  struct lendle_list inits = nodes[il].list;
  struct ann a = place_ann(F, p);
  int32_t root = p_root(F, p);
  if (a.is_array) {
    // an array of pointers: what its elements point to (the one element
    // place stands for all of them; the ones not given are NULL)
    int32_t ep = p_index(F, p);
    bool track = tracks_alias_at(F, ep);
    lendle_id at = F->places[p].type;
    const struct iset *ets = NULL;
    if (track && (at < 0 || inits.n < F->tu->types[at].count))
      ets = iset_one(F->A, ALIAS_NULL);
    for (uint32_t i = 0; i < inits.n; i++) {
      if (!a.is_ptr && a.rec >= 0 && nodes[inits.v[i]].kind == LENDLE_N_INITLIST) {
        // an array of structs: each element initializes the one element place
        init_list(F, S, p_index(F, p), inits.v[i], site, loc);
        continue;
      }
      struct LT(absval, r) x = val(F, inits.v[i]);
      if (track) {
        const struct iset *ts = nodes[inits.v[i]].kind == LENDLE_N_IMPLICIT ? NULL : targets(F, S, &x);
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
  const struct lendle_record *rec = &F->tu->records[a.rec];
  if (!rec->has_def || rec->is_union)
    return;
  uint32_t i = 0;
  for (uint32_t k = 0; k < rec->fields.n; k++) {
    int32_t f = rec->fields.v[k];
    if (i >= inits.n)
      break;
    int32_t init = inits.v[i++];
    struct ann fa = type_ann(F, F->tu->fields[f].type);
    int32_t fp = p_field(F, p, f);
    if (nodes[init].kind == LENDLE_N_INITLIST) {
      init_list(F, S, fp, init, site, loc);
      continue;
    }
    struct LT(absval, r) x = val(F, init);
    if (nodes[init].kind == LENDLE_N_IMPLICIT)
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
  const struct lendle_node *nodes = F->nodes;
  const struct lendle_node *n = &nodes[e];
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
  if (n->a >= 0 && nodes[n->a].kind == LENDLE_N_INITLIST) {
    init_list(F, S, var, n->a, e, n->loc);
  } else if (n->a >= 0) {
    struct LT(absval, r) v = val(F, n->a);
    store(F, S, var, &a, &v, e, n->loc);
  }
}

lifetimes(r) static void decl_stmt(struct LT(fa, r) *F, struct LT(state, r) *S,
                                   int32_t e) {
  const struct lendle_node *nodes = F->nodes;
  const struct lendle_node *n = &nodes[e];
  for (uint32_t i = 0; i + 1 < n->list.n; i += 2) {
    int32_t var = n->list.v[i], init = n->list.v[i + 1];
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
    if (nodes[init].kind == LENDLE_N_INITLIST) {
      init_list(F, S, var, init, e, n->loc);
      continue;
    }
    struct LT(absval, r) v = val(F, init);
    store(F, S, var, &a, &v, e, n->loc);
  }
}

// byLt: lifetime name -> loans flowing in under it, for one call.
struct lifetimes(r) ltmap {
  lendle_id *mut(r) lt;
  const struct iset *ref(r) *mut(r) set;
  uint32_t n, cap;
};

lifetimes(r) static uint32_t lt_slot(const struct arena *ref(r) A, struct LT(ltmap, r) *m,
                                     lendle_id lt) {
  for (uint32_t i = 0; i < m->n; i++)
    if (m->lt[i] == lt)
      return i;
  if (m->n == m->cap) {
    uint32_t cap = m->cap * 2 + 4;
    lendle_id *nl = arena_alloc(A, cap * sizeof(lendle_id));
    const struct iset *ref(r) *mut(r) ns = arena_alloc(A, cap * sizeof(const struct iset *));
    if (m->n) {
      memcpy(nl, m->lt, m->n * sizeof(lendle_id));
      memcpy(ns, m->set, m->n * sizeof(const struct iset *));
    }
    m->lt = nl;
    m->set = ns;
    m->cap = cap;
  }
  m->lt[m->n] = lt;
  m->set[m->n] = NULL;
  return m->n++;
}

lifetimes(r) static void lt_union(const struct arena *ref(r) A, struct LT(ltmap, r) *m,
                                  lendle_id lt, const struct iset *ref(r) s) {
  uint32_t i = lt_slot(A, m, lt);
  m->set[i] = iset_union(A, m->set[i], s);
}

lifetimes(r) static const struct iset *ref(r) lt_get(const struct arena *ref(r) A,
                                                     struct LT(ltmap, r) *m, lendle_id lt) {
  uint32_t i = lt_slot(A, m, lt);
  return m->set[i];
}

// An owned 'void *' type: raw memory. Nothing in it is typed, so it can't
// hold owned fields the caller knows about.
lifetimes(r) static bool void_own(const struct LT(fa, r) *F, lendle_id type) {
  if (type < 0)
    return false;
  const struct lendle_type *t = &F->tu->types[type];
  return t->is_ptr && t->kind == LENDLE_PK_OWN && t->pointee >= 0 &&
         F->tu->types[t->pointee].is_void;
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
    if (as->v[k] == ALIAS_UNKNOWN)
      continue;
    if (init)
      erase_sub(F, S, as->v[k]);
    else
      erase_live(F, S, as->v[k]);
    if (!p_has_deref(F, as->v[k]))
      own_fields_init(F, S, as->v[k], aloc, !init);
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
    if (as->v[k] == ALIAS_UNKNOWN)
      continue;
    erase_sub(F, S, as->v[k]);
    set_fields(F, S, as->v[k], rec, NUL, aloc, 0, false);
  }
}

// Add `bits` to every owned field of struct storage P (nested members
// included).
lifetimes(r) static void fields_or(struct LT(fa, r) *F, struct LT(state, r) *S, int32_t p,
                                   lendle_id rec, uint8_t bits, uint32_t depth) {
  const struct lendle_record *R = &F->tu->records[rec];
  if (!R->has_def || R->is_union || depth > FIELD_DEPTH)
    return;
  for (uint32_t i = 0; i < R->fields.n; i++) {
    struct ann fa;
    int32_t fp = field_place(F, p, R->fields.v[i], &fa);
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
  if (p_depth(F, q) == 1 && F->places[q].pk == PK_DEREF)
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
      if (as->v[k] == ALIAS_UNKNOWN)
        continue;
      erase_live(F, S, as->v[k]);
      set_fields(F, S, as->v[k], qa.rec, MOVED, aloc, 0, true);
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
      err(F, aloc, LENDLE_D_UntrackedEffect, 2, untracked_text(v->untracked ? v->untracked : UT_OTHER),
          eff);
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
    int32_t p = ord_place(F, S->owned.v[i].ord);
    struct owninfo a = lookup_own(F, &eff, p), b = lookup_own(F, none, p);
    if (a.bits == b.bits)
      continue;
    S->owned.v[i].ver = site;
    S->owned.v[i].okb = when_ok ? a.bits : b.bits;
    S->owned.v[i].errb = when_ok ? b.bits : a.bits;
    if (!S->owned.v[i].where)
      S->owned.v[i].where = a.where ? a.where : aloc;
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
                                  .ret_mem = RM_NONE};

// The callee's implicit 'region outlives lifetime x: a borrowed parameter
// with lifetime x reaches a 'region field (p: &'a T<'r> gives 'r: 'a), so
// region memory may come back under x.
lifetimes(r) static bool sig_region_outlives(struct LT(fa, r) *F, const struct LT(sig, r) *s,
                                             lendle_id x) {
  if (x == F->T->s_static || x == F->T->s_region || x == LT_NONE || x == LT_FAILED)
    return false;
  for (uint32_t i = 0; i < s->np; i++)
    if (s->plt[i] == x && ann_borrow(&s->params[i]) && reaches_region(F, &s->params[i]))
      return true;
  return false;
}

// The callee's implicit 'region at this call: the innermost region open
// here, else this function's own.
lifetimes(r) static int32_t current_region_loan(struct LT(fa, r) *F, const struct LT(state, r) *S,
                                                int32_t e) {
  if (S->regions.n)
    return mk_region_loan(F, e, S->regions.v[S->regions.n - 1]);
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
      struct loan L = F->loans[v->outer->v[i]];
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
        if (!iset_has(ls, old->v[k]))
          t = iset_add(F->A, t, old->v[k] * 2 + (when_ok ? 0 : 1));
      for (uint32_t k = 0; k < iset_size(ls); k++)
        if (!iset_has(old, ls->v[k]))
          t = iset_add(F->A, t, ls->v[k] * 2 + (when_ok ? 1 : 0));
      lunion(F, &S->outer, root, ls);
      if (iset_size(t) > 1)
        vm_set(F->A, &S->stl, root, t);
    } else if (strong) {
      if (F->deref_loans[root]) {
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
      if (F->loans[old->v[k]].param == root)
        keep = iset_add(F->A, keep, old->v[k]);
    lset(F, &S->inner, root, keep);
  } else
    lunion(F, &S->inner, root, ls);
  // through a local alias (pp = &s; get(pp, b)): in what it points to
  const struct iset *as = aliases(F, S, q);
  for (uint32_t i = 0; i < iset_size(as); i++) {
    int32_t t = as->v[i];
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
  if (s->tie[j] == (int32_t)i && s->params[j].kind == LENDLE_PK_REF)
    return true;
  if (s->itie[j] == (int32_t)i || s->atie[j] == (int32_t)i)
    return true; // (a mut(bk) pointee or field is still a borrow of bk, checked as one below)
  return false;
}

// Argument j is tied by a shared borrow to an owned parameter.
lifetimes(r) static bool tied_to_own(const struct LT(fa, r) *F, const struct LT(sig, r) *s,
                                     uint32_t j) {
  if (j >= s->np)
    return false;
  for (uint32_t i = 0; i < s->np; i++)
    if (i != j && ann_own(&s->params[i]) && shared_tie(F, s, j, i))
      return true;
  return false;
}

// HELD without the loans the arguments tied to argument i by a shared
// borrow carry into what place X (argument i's) points to.
lifetimes(r) static const struct iset *ref(r) minus_tied(struct LT(fa, r) *F,
                                                         const struct LT(sig, r) *s,
                                                         const struct LT(absval, r) *av,
                                                         const struct iset *ref(r) *argLoans,
                                                         uint32_t na, int32_t i, int32_t x,
                                                         const struct iset *ref(r) held) {
  if (!iset_size(held))
    return held;
  const struct iset *t = NULL;
  for (uint32_t j = 0; j < na; j++) {
    if (j == (uint32_t)i || !shared_tie(F, s, j, (uint32_t)i))
      continue;
    t = iset_union(F->A, t, iset_union(F->A, argLoans[j], av[j].outer));
    if (s->itie[j] == i || s->atie[j] == i)
      t = iset_union(F->A, t, av[j].inner);
  }
  if (!iset_size(t))
    return held;
  const struct iset *out = NULL;
  for (uint32_t k = 0; k < iset_size(held); k++) {
    int32_t l = held->v[k];
    struct loan L = F->loans[l];
    bool below = L.place >= 0 && L.place != x && !L.mut && is_prefix(F, x, L.place);
    if (!(below && iset_has(t, l)))
      out = iset_add(F->A, out, l);
  }
  return out;
}

lifetimes(r) static struct LT(absval, r) call(struct LT(fa, r) *F,
                                              struct LT(state, r) *S, int32_t e) {
  const struct lendle_node *nodes = F->nodes;
  const struct lendle_node *n = &nodes[e];
  const struct arena *A = F->A;
  struct LT(absval, r) res = av_unknown();
  bool direct = n->sig >= 0;
  const struct LT(sig, r) *sig = direct ? &F->sigs[n->sig] : &no_sig;
  uint32_t na = n->list.n / 2;
  struct LT(absval, r) *av = arena_alloc(A, (na + 1) * sizeof(struct LT(absval, r)));
  const struct iset *ref(r) *mut(r) argLoans = arena_zalloc(A, (na + 1) * sizeof(const struct iset *));
  struct LT(ivec, r) *created = arena_zalloc(A, (na + 1) * sizeof(struct LT(ivec, r)));
  bool *createdMut = arena_zalloc(A, na + 1);
  struct LT(ltmap, r) byLt = {NULL, NULL, 0, 0};
  const struct iset *allPtrLoans = NULL;
  const struct iset *rgn = NULL; // region loans given to the call
  bool moved = false; // an earlier argument of this call moved something
  struct LT(state, r) none; // the state if a status-correlated effect doesn't happen
  memset(&none, 0, sizeof none);

  // a status-correlated call: its site, which tags the effects that
  // depend on its result
  uint8_t site = 0;
  if (direct && sig->status) {
    site = F->site_of[e];
    if (!site && F->nsites < 255) {
      site = (uint8_t)++F->nsites;
      F->site_of[e] = site;
      F->site_node[site] = e;
    }
  }

  // Borrows tied to a parameter (docs/core.md): an argument tied by a
  // shared borrow to an owned parameter (a cursor into the buffer the
  // callee takes) is read first, before that buffer moves into the call
  // (ord); a variable this call overwrites through an uninit or in/out
  // out-parameter doesn't hold its old loans past it (scope_skip).
  for (uint32_t i = 0; i < na; i++) {
    av[i] = val(F, n->list.v[2 * i]);
    // (f(&p): the callee may re-point p)
    if (av[i].has_addr)
      via_changed(F, S, av[i].addr);
  }
  if (direct && sig->tie_err == TE_FNPTR && F->reporting)
    err(F, n->loc, LENDLE_D_TieBad, 2, "a function pointer type",
        "it can't tie a borrow to the result (ref(return), ref(p, return)): its parameter names "
        "aren't part of the type; call the function by name");
  uint32_t *ord = arena_alloc(A, (na + 1) * sizeof(uint32_t));
  bool *done = arena_zalloc(A, na + 1);
  uint32_t no = 0;
  for (uint32_t i = 0; i < na; i++)
    if (direct && tied_to_own(F, sig, i))
      ord[no++] = i;
  for (uint32_t i = 0; i < na; i++)
    if (!(direct && tied_to_own(F, sig, i)))
      ord[no++] = i;
  uint32_t skip0 = F->scope_skip.n;
  for (uint32_t i = 0; i < na && direct && i < sig->np; i++) {
    struct ann pa = sig->params[i];
    if (!((pa.is_uninit && pa.when == LENDLE_WHEN_ALWAYS && sig->ilt[i] != LT_NONE) || sig->inout[i]))
      continue;
    if (av[i].has_addr && p_depth(F, av[i].addr) == 0)
      ivec_push(A, &F->scope_skip, p_root(F, av[i].addr) * 2);
    else if (av[i].has_place && p_depth(F, av[i].place) == 0 && av[i].ann.is_ptr && !av[i].derived)
      ivec_push(A, &F->scope_skip, av[i].place * 2 + 1);
  }

  for (uint32_t oi = 0; oi < na; oi++) {
    uint32_t i = ord[oi];
    int32_t arg = n->list.v[2 * i];
    lendle_loc aloc = (lendle_loc)n->list.v[2 * i + 1];
    struct LT(absval, r) v = av[i];
    // an effect that happens only on success (failure): the state if it
    // doesn't, joined in afterwards
    // (past 255 call sites the outcome can't be tracked: both are kept,
    // untagged, so the place is only maybe taken, which no test resolves)
    bool cond = i < sig->np && sig->params[i].when != LENDLE_WHEN_ALWAYS;
    if (cond)
      state_copy(A, &none, S);
    do {
      // sink2(p, p): the arguments were read before any of them moved, so
      // check again what an earlier one moved
      if (moved && v.has_place)
        own_use(F, S, v.place, aloc, true, false);
      // a struct passed by value moves its owned fields into the callee
      struct ann ta = type_ann(F, nodes[arg].type);
      if (struct_owns(F, &ta)) {
        // (in the `...` of a function not known to only lend: as an owner
        // there, h67, h75)
        if (direct && !(i < sig->np) && sig->variadic && !sig->system &&
            sig->format == LENDLE_FMT_NONE && F->reporting) {
          struct LT(sbuf, r) b = {NULL, 0, 0};
          sb_add(F->A, &b, v.has_place ? "'" : "the result of '");
          sb_add(F->A, &b, v.has_place ? place_name(F, v.place) : callee_name(F, v.callee, "a call"));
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
        pa = sig->params[i];
      else if (nodes[arg].flags & LENDLE_F_PTR) {
        pa.is_ptr = true;
        // variadic / unknown: assume read only, except scanf's outputs
        pa.pointee_const = !(direct && (sig->builtin == B_SCANF || sig->format == LENDLE_FMT_SCANF));
        // ...and a checked variadic function may write through a pointer
        // to non-const data it gets there (va_arg is a plain T *): lent
        // mutably (h75)
        // (not a string literal: char[] in C, but never written)
        int32_t lit = arg;
        while (lit >= 0 && (nodes[lit].kind == LENDLE_N_ICAST || nodes[lit].kind == LENDLE_N_ECAST))
          lit = nodes[lit].a;
        if (direct && sig->variadic && !sig->system && sig->format == LENDLE_FMT_NONE &&
            !type_ann(F, nodes[arg].type).pointee_const &&
            !(lit >= 0 && nodes[lit].kind == LENDLE_N_STRING))
          pa.pointee_const = false;
        // an owner in the `...` of a function that isn't known to only
        // lend it (libc, a printf- or scanf-style format): it may take it
        // (va_arg into an owner), and nothing says so (fail closed, h67).
        // What it holds afterwards is unknown, so nothing follows on.
        if (direct && sig->variadic && !sig->system && sig->format == LENDLE_FMT_NONE &&
            (ann_own(&v.ann) || v.k == V_OWN || v.own_temp) && v.k != V_NULL && !v.derived) {
          if (F->reporting)
          {
            struct LT(sbuf, r) b = {NULL, 0, 0};
            sb_add(F->A, &b, v.has_place ? "'" : "the result of '");
            sb_add(F->A, &b, v.has_place ? place_name(F, v.place) : callee_name(F, v.callee, "a call"));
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
            for (uint32_t k = 0; k < created[j].n && done[j]; k++) {
              struct loan L = F->loans[created[j].v[k]];
              if (L.place < 0 || !is_prefix(F, v.place, L.place))
                continue;
              if (err(F, aloc, sig->builtin == B_FREE ? LENDLE_D_FreeBorrowed : LENDLE_D_MoveBorrowed,
                      1, place_name(F, v.place), NULL))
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
          F->held_own = minus_tied(F, sig, av, argLoans, na, (int32_t)i, v.place, F->held_own);
        if (sig->builtin == B_FREE && (int32_t)i == sig->take) {
          free_value(F, S, &v, d, n->loc, aloc);
        } else {
          flow_own(F, S, &v, d, aloc);
        }
        F->held_own = saved_own;
        // a temporary taken on one outcome only: on the other nobody owns
        // it, as nothing names it (list_add(l, strdup(s)), h51)
        if (known && v.own_temp && F->reporting &&
            (sig->eff[i].self[OK_SIDE] == POST_UNTOUCHED ||
             sig->eff[i].self[ERR_SIDE] == POST_UNTOUCHED))
          err(F, aloc, LENDLE_D_OwnTempTakenOnOne, 2, callee_name(F, v.callee, ""),
              callee_name(F, sig->name, "the callee"));
        moved = true;
        for (uint32_t j = 0; j < sig->pargs[i].n; j++)
          lt_union(A, &byLt, sig->pargs[i].v[j], v.inner);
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
                          (nodes[n->list.v[2]].flags & LENDLE_F_NPC));
        argLoans[i] = flow_borrow(F, S, &v, mutDest, arg, aloc, &created[i]);
        F->lend_uninit = false;
        createdMut[i] = mutDest;
        // &owner for a checked T ** parameter: the callee may put a borrowed
        // pointer where the caller keeps an owner (Rust: &mut Box<T> isn't
        // &mut &T)
        // (a raw slot: check_raw's slot rule says so, h79)
        if (known && v.has_addr && mutDest && !pa.pointee_const && pa.inner_kind != LENDLE_PK_OWN &&
            pa.inner_kind != LENDLE_PK_RAW && F->reporting && !F->tu->sigs[n->sig].system && !F->tu->sigs[n->sig].unsafe_file) {
          struct ann oa = place_ann(F, v.addr);
          lendle_id pt = nodes[arg].type >= 0 ? F->tu->types[nodes[arg].type].pointee : -1;
          if (ann_own(&oa) && !oa.is_array && pt >= 0 && F->tu->types[pt].is_ptr)
            err(F, aloc, LENDLE_D_OwnerAsPlainPP, 2, place_name(F, v.addr),
                callee_name(F, sig->name, "the callee"));
        }
        if (known && ann_borrow(&pa) &&
            (sig->plt[i] == F->T->s_static || !arena_param(F, sig, (int32_t)i)))
          check_lt_dest(F, sig->plt[i], iset_union(A, argLoans[i], v.inner), aloc, false, &v, NULL);
        // &p for a T ** (strtok_r's saveptr, strtol's end): the result may
        // point where p points, not at p itself
        lendle_id at = nodes[arg].type;
        if (v.has_addr && at >= 0 && F->tu->types[at].pointee >= 0 &&
            F->tu->types[F->tu->types[at].pointee].is_ptr)
          allPtrLoans = iset_union(A, allPtrLoans, v.inner);
        else
          allPtrLoans = iset_union(A, allPtrLoans, argLoans[i]);
        if (known && ann_borrow(&pa))
          lt_union(A, &byLt, sig->plt[i], argLoans[i]);
        if (known)
          for (uint32_t j = 0; j < sig->pargs[i].n; j++)
            lt_union(A, &byLt, sig->pargs[i].v[j], v.inner);
        // T *ref(a) *out: what *out points to comes in under a (not for
        // an out-only T *ref(a) *uninit out, which the callee doesn't read)
        if (known && sig->ilt[i] != LT_NONE && !pa.is_uninit)
          lt_union(A, &byLt, sig->ilt[i], v.inner);
        // region memory the callee is given: kept 'region parameters, and
        // what a struct argument reaches
        if (known && ann_borrow(&pa) && sig->plt[i] == F->T->s_region)
          rgn = iset_union(A, rgn, region_loans(F, argLoans[i]));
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
            (nodes[n->list.v[2]].flags & LENDLE_F_NPC)) {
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
          ef = sig->eff[i];
        else if (mutDest)
          ef.post[0] = ef.post[1] = POST_KEEP;
        uint8_t post = ef.post[pa.when == LENDLE_WHEN_ERR ? ERR_SIDE : OK_SIDE];
        arg_effect(F, S, &v, &ef, post, aloc, true);
        continue;
      }
      if (known)
        for (uint32_t j = 0; j < sig->pargs[i].n; j++)
          lt_union(A, &byLt, sig->pargs[i].v[j], v.inner);
      if (known && reaches_region(F, &pa))
        rgn = iset_union(A, rgn, region_loans(F, v.inner));
      if (v.own_temp && F->reporting)
        err(F, aloc, LENDLE_D_OwnTempBorrowed, 1, callee_name(F, v.callee, ""), NULL);
    } while (0);
    done[i] = true;
    if (cond)
      cond_effect(F, S, &none, &v, &sig->params[i], &sig->eff[i], site, aloc);
  }
  F->scope_skip.n = skip0;

  // A trusted callee (libc) given &p for a T ** parameter may store in p a
  // pointer into its other arguments (strtol's end, strtok_r's saveptr).
  // strtol's end points into its string (and is always set), strtok_r's
  // saveptr too, strsep's *stringp into what it pointed to
  if (direct && sig->out_i >= 0 && (uint32_t)sig->out_i < na) {
    int32_t s = sig->out_src;
    const struct iset *ls =
        s >= 0 && (uint32_t)s < na ? iset_union(A, argLoans[s], av[s].outer) : NULL;
    out_store(F, S, &av[sig->out_i], ls, sig->builtin == B_STRTOL, 0, false,
              (lendle_loc)n->list.v[2 * sig->out_i + 1]);
  }
  if (n->sig >= 0 && !sig->builtin && (F->tu->sigs[n->sig].system || F->tu->sigs[n->sig].unsafe_file) &&
      !F->tu->sigs[n->sig].annotated)
    for (uint32_t i = 0; i < na; i++) {
      int32_t arg = n->list.v[2 * i];
      lendle_id t = nodes[arg].type;
      if (!av[i].has_addr || t < 0 || F->tu->types[t].pointee < 0 ||
          !F->tu->types[F->tu->types[t].pointee].is_ptr)
        continue;
      int32_t q = av[i].addr;
      struct ann qa = place_ann(F, q);
      if (!ann_borrow(&qa) || qa.is_array)
        continue;
      const struct iset *ls = NULL;
      for (uint32_t j = 0; j < na; j++)
        if (j != i)
          ls = iset_union(A, ls, iset_union(A, argLoans[j], av[j].outer));
      lunion(F, p_depth(F, q) == 0 ? &S->outer : &S->inner, p_root(F, q), ls);
      if (p_depth(F, q) == 0)
        vm_erase(&S->stl, p_root(F, q));
    }

  // two arguments of one call that conflict
  if (F->reporting)
    for (uint32_t i = 0; i < na; i++) {
      if (!createdMut[i])
        continue;
      for (uint32_t c = 0; c < created[i].n; c++) {
        struct loan L = F->loans[created[i].v[c]];
        for (uint32_t j = 0; j < na; j++) {
          if (j == i)
            continue;
          // memmove's two pointers may overlap (Rust's copy_within)
          if (sig->builtin == B_MEMMOVE && i + j == 1)
            continue;
          // what the argument carries inside (a struct value's borrowed
          // fields, what *pp points to) counts too
          const struct iset *other = iset_union(A, argLoans[j], av[j].outer);
          other = iset_union(A, other, av[j].inner);
          // tied to argument i by a shared borrow (ref(bk)): a shared
          // borrow of what i points to may go along (f(&v, &v[0])); a
          // mutable one may not (the context-object rule)
          bool tied = direct && shared_tie(F, sig, j, i);
          bool hit = false;
          for (uint32_t k = 0; k < iset_size(other); k++) {
            struct loan M = F->loans[other->v[k]];
            if (tied && !M.mut)
              continue;
            if (M.place >= 0 && overlap(F, M.place, L.place) &&
                !through_ref(F, M.place, p_depth(F, M.place))) {
              if (err(F, (lendle_loc)n->list.v[2 * j + 1],
                      createdMut[j] && M.mut ? LENDLE_D_ArgMutTwice : LENDLE_D_ArgMutShared, 1,
                      place_name(F, L.place), NULL))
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
      ms = iset_union(A, ms, av[i].marks);
    if (!iset_size(ms)) {
      err(F, n->loc, LENDLE_D_RegionUnknown, 1, callee_name(F, sig->name, ""), NULL);
    } else {
      uint32_t idx = S->regions.n;
      for (uint32_t k = 0; k < S->regions.n; k++)
        if (iset_has(ms, S->regions.v[k])) {
          idx = k;
          break;
        }
      if (idx == S->regions.n) {
        err(F, n->loc, LENDLE_D_RegionAlreadyReleased, 1, callee_name(F, sig->name, ""), NULL);
      } else {
        if (F->reporting) {
          uint32_t ns = in_scope(F, S);
          for (uint32_t k = 0; k < ns; k++) {
            struct loan L = F->loans[F->scope_loan.v[k]];
            bool popped = false;
            for (uint32_t q = idx; q < S->regions.n; q++)
              if (S->regions.v[q] == L.region)
                popped = true;
            if (L.region >= 0 && popped && F->scope_var.v[k] >= 0) {
              int32_t holder = F->scope_var.v[k];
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
        S->regions.n = idx;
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
    struct ann pa = sig->params[i];
    if (!pa.is_ptr || pa.pointee_const || pa.kind == LENDLE_PK_REF || !reaches_region(F, &pa))
      continue;
    int32_t owner = av[i].has_addr ? p_root(F, av[i].addr) : av[i].inner_owner;
    if (owner < 0)
      continue;
    const struct iset *ri = iset_add(A, rgn, current_region_loan(F, S, e));
    lunion(F, &S->inner, owner, ri);
    bool visible = av[i].has_addr ? visible_place(F, S, av[i].addr)
                                  : is_param(F, owner) && av[i].has_place && av[i].place == owner;
    if (visible && F->reporting)
      check_region(F, ri, (lendle_loc)n->list.v[2 * i + 1], true);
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
    if (F->reporting && !F->res_dest[e])
      err(F, n->loc, LENDLE_D_ResultNotStored, 2, callee_name(F, sig->name, ""),
          "an out-parameter");
  }

  // loans flowing into mut parameters whose pointee carries a lifetime
  for (uint32_t i = 0; i < na && direct && i < sig->np; i++) {
    struct ann pa = sig->params[i];
    if (!pa.is_ptr || pa.pointee_const || sig->pargs[i].n == 0)
      continue;
    if (pa.kind == LENDLE_PK_REF)
      continue;
    int32_t owner = av[i].has_addr ? p_root(F, av[i].addr) : av[i].inner_owner;
    if (owner < 0)
      continue;
    const struct iset *got = NULL, *gotr = NULL;
    // (what the struct already held isn't stored by the call: inner loans
    // are by variable, so its 'region fields' loans are among them)
    const struct iset *before = vm_get(&S->inner, owner);
    for (uint32_t j = 0; j < sig->pargs[i].n; j++) {
      lendle_id x = sig->pargs[i].v[j];
      if (lt_ownp(x))
        continue;
      for (uint32_t k = 0; k < byLt.n; k++)
        if (byLt.lt[k] == x) {
          lunion(F, &S->inner, owner, byLt.set[k]);
          if (x == F->T->s_region)
            gotr = iset_union(A, gotr, byLt.set[k]);
          else
            got = iset_union(A, got, byLt.set[k]);
        }
    }
    // into a struct the caller can see (view_set(v, s) with v a
    // parameter): checked like a store of those borrows into it. What
    // came in under 'region is checked by the region rules above, except
    // for the struct's own 'region placeholder; under another lifetime,
    // region memory is checked here like any borrow (h45).
    int32_t q = av[i].has_addr ? av[i].addr
                : av[i].has_place && av[i].ann.is_ptr && !av[i].derived ? p_deref(F, av[i].place)
                                                                        : -1;
    if (q >= 0 && F->reporting)
      for (uint32_t k = 0; k < iset_size(gotr); k++)
        if (!region_loan(F, gotr->v[k]))
          got = iset_add(A, got, gotr->v[k]);
    if (q >= 0 && F->reporting && iset_size(before)) {
      const struct iset *fresh = NULL;
      for (uint32_t k = 0; k < iset_size(got); k++)
        if (!loan_covered(F, before, got->v[k]))
          fresh = iset_add(A, fresh, got->v[k]);
      got = fresh;
    }
    if (q >= 0 && F->reporting && iset_size(got)) {
      struct LT(absval, r) x = av_unknown();
      x.inner = got;
      struct ann qa = place_ann(F, q);
      check_store_escape(F, q, &qa, NULL, &x, (lendle_loc)n->list.v[2 * i + 1]);
    }
  }

  // T *ref(a) *out (or an unannotated T ** of a checked callee): the
  // pointer the argument points to may now hold what the callee was given
  // under a, or its old value (Rust's &mut &'a T: its lifetime takes in
  // both). Under 'region, the caller's current region, as for a result.
  for (uint32_t i = 0; i < na && direct && i < sig->np; i++) {
    lendle_id x = sig->ilt[i];
    struct ann pa = sig->params[i];
    if (x == LT_NONE || pa.pointee_const || pa.kind == LENDLE_PK_REF)
      continue;
    // (an in-only array of cursors into a buffer the callee takes: the
    // callee can't put anything there that outlives the call)
    if (lt_ownp(x) && !sig->inout[i])
      continue;
    const struct iset *ls = NULL;
    if (x != F->T->s_static) {
      ls = lt_get(A, &byLt, x);
      if (sig_region_outlives(F, sig, x))
        ls = iset_add(A, ls, current_region_loan(F, S, e));
      if (x == F->T->s_region && S->regions.n)
        ls = iset_add(A, ls, mk_region_loan(F, e, S->regions.v[S->regions.n - 1]));
      else if (x == F->T->s_region && !iset_size(ls))
        ls = iset_one(A, mk_base_region_loan(F, e));
    }
    // T *ref(a) *uninit out: always set (unless its effect depends on the
    // status), so the old value is gone
    // (on_ok: only on success, which a test of the status tells apart)
    // (ref(x, return): in/out, rewritten to point into the result, or into
    // the buffer it came in with when that is what is returned)
    bool strong = (pa.is_uninit && pa.when == LENDLE_WHEN_ALWAYS) || sig->inout[i];
    uint8_t cs = pa.is_uninit && pa.when != LENDLE_WHEN_ALWAYS ? site : 0;
    out_store(F, S, &av[i], ls, strong, cs, pa.when == LENDLE_WHEN_OK,
              (lendle_loc)n->list.v[2 * i + 1]);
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
          if (ann_own(&sig->params[i]) && !(nodes[n->list.v[2 * i]].flags & LENDLE_F_NPC))
            given = true;
        res.fresh = !given;
      }
      res.zeroed = sig->ret_mem == RM_ZEROED;
      if (sig->builtin == B_REALLOC && sig->take >= 0 && (uint32_t)sig->take < na)
        res.inner = av[sig->take].inner; // the block keeps what was stored in it
      for (uint32_t j = 0; j < sig->rargs.n; j++) {
        res.inner = iset_union(A, res.inner, lt_get(A, &byLt, sig->rargs.v[j]));
        if (sig_region_outlives(F, sig, sig->rargs.v[j]))
          res.inner = iset_add(A, res.inner, current_region_loan(F, S, e));
      }
    } else if (ann_borrow(&r)) {
      res.k = V_BORROW;
      res.outer = lt_get(A, &byLt, sig->rlt);
      if (sig_region_outlives(F, sig, sig->rlt))
        res.outer = iset_add(A, res.outer, current_region_loan(F, S, e));
      if (sig->rlt == F->T->s_region && S->regions.n)
        res.outer = iset_add(A, res.outer, mk_region_loan(F, e, S->regions.v[S->regions.n - 1]));
      else if (sig->rlt == F->T->s_region && !iset_size(res.outer))
        res.outer = iset_one(A, mk_base_region_loan(F, e));
      for (uint32_t j = 0; j < sig->rargs.n; j++) {
        res.inner = iset_union(A, res.inner, lt_get(A, &byLt, sig->rargs.v[j]));
        if (sig_region_outlives(F, sig, sig->rargs.v[j]))
          res.inner = iset_add(A, res.inner, current_region_loan(F, S, e));
      }
      // T *ref(a) *mut(b) result: what it points to holds borrows of a
      if (sig->rilt != LT_NONE && sig->rilt != F->T->s_static && sig->rilt != F->T->s_region)
        res.inner = iset_union(A, res.inner, lt_get(A, &byLt, sig->rilt));
    } else {
      res.k = V_RAW;
      res.outer = allPtrLoans;
      for (uint32_t i = 0; i < na; i++)
        res.outer = iset_union(A, res.outer, av[i].outer);
      // strtok_r(s, delim, &save), strsep(&s, delim): into the string,
      // not the delimiters
      if (sig->builtin == B_STRTOK && sig->out_i >= 0 && (uint32_t)sig->out_i < na) {
        int32_t s = sig->out_src;
        res.outer = av[sig->out_i].inner;
        if (s >= 0 && (uint32_t)s < na)
          res.outer = iset_union(A, res.outer, iset_union(A, argLoans[s], av[s].outer));
      }
    }
  } else if (sig->rargs.n || struct_owns(F, &r)) {
    res.k = V_SCALAR;
    res.own_struct = struct_owns(F, &r);
    for (uint32_t j = 0; j < sig->rargs.n; j++) {
      lendle_id x = sig->rargs.v[j];
      const struct iset *got = lt_get(A, &byLt, x);
      res.inner = iset_union(A, res.inner, got);
      if (sig_region_outlives(F, sig, x))
        res.inner = iset_add(A, res.inner, current_region_loan(F, S, e));
      if (x == F->T->s_region && S->regions.n)
        res.inner = iset_add(A, res.inner, mk_region_loan(F, e, S->regions.v[S->regions.n - 1]));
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
    int32_t q = av[0].has_addr ? av[0].addr
                : av[0].has_place && av[0].ann.is_ptr && !av[0].derived ? p_deref(F, av[0].place) : -1;
    int32_t sp = av[1].has_addr ? av[1].addr
                 : av[1].has_place && av[1].ann.is_ptr && !av[1].derived ? p_deref(F, av[1].place) : -1;
    if (q >= 0 && sp >= 0 && shared_behind(F, sp)) {
      struct ann qa = place_ann(F, q);
      if (!qa.is_ptr && !qa.is_array && struct_owns(F, &qa)) {
        erase_sub(F, S, q);
        set_fields(F, S, q, qa.rec, UNINIT | COPIED, n->loc, 0, false);
      }
    }
  }
  // memcpy(p, s, n) is p (f24): the argument's value, as if written alone
  if (direct && sig->ret_arg0 && na >= 1 && av[0].ann.is_ptr && !(n->flags & LENDLE_F_DISCARDED))
    return av[0];
  return res;
}

// Whether returning node A is a success or a failure of this function
// (OUT_*), or the status of call site s with the same idea of success
// (-s: `return g(&x);`, `rc = g(&x); return rc;`).
lifetimes(r) static int32_t ret_outcome(struct LT(fa, r) *F, const struct LT(state, r) *S,
                                        int32_t a) {
  const struct lendle_node *rn = &F->nodes[a];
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
  if (iset_size(v.status) == 1 && is_konst(v.status->v[0]))
    return self_outcome(F, LENDLE_REL_EQ, konst_val(v.status->v[0]));
  // a pointer known not to be NULL: a string literal, &x, an array
  if (F->self->ret.is_ptr) {
    int32_t x = a;
    while (x >= 0 && (F->nodes[x].kind == LENDLE_N_ICAST || F->nodes[x].kind == LENDLE_N_ECAST ||
                      F->nodes[x].kind == LENDLE_N_FULL))
      x = F->nodes[x].a;
    if ((x >= 0 && F->nodes[x].kind == LENDLE_N_STRING) || (v.has_addr && !v.derived))
      return self_outcome(F, LENDLE_REL_NE, 0);
  }
  // (a flag holds a test of a status, not the status: f12)
  int32_t r = a;
  while (r >= 0 && (F->nodes[r].kind == LENDLE_N_ICAST || F->nodes[r].kind == LENDLE_N_FULL))
    r = F->nodes[r].a;
  bool flag = r >= 0 && F->nodes[r].kind == LENDLE_N_VAR && F->nodes[r].var >= 0 &&
              F->flag_rel[F->nodes[r].var];
  if (!flag && iset_size(v.status) == 1 && v.status->v[0] != 0) {
    int32_t x = v.status->v[0];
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
    int32_t pv = F->retout.v[i];
    const struct iset *ls = vm_get(&S->inner, pv);
    for (uint32_t k = 0; k < iset_size(ls); k++) {
      struct loan L = F->loans[ls->v[k]];
      const char *what = NULL;
      if (L.param == RES_LOAN) {
        if (v->rloan != ls->v[k])
          what = "the result of a call";
      } else if (L.place >= 0) {
        int32_t b = owned_base(F, L.place);
        if (b < 0)
          continue;
        bool in = v->has_place && !v->derived && (b == v->place || canon(F, S, b) == canon(F, S, v->place));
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
  const struct lendle_node *nodes = F->nodes;
  const struct lendle_node *n = &nodes[e];
  if (n->a < 0)
    return;
  if (F->self->status && F->cur_block >= 0)
    F->ret_out[F->cur_block] = ret_outcome(F, S, n->a);
  // ok_unless(-1): the status is -1 or not negative (status_outcome)
  if (F->reporting && F->self->ok_rel == LENDLE_REL_NE && F->self->ok_k < 0 &&
      (nodes[n->a].flags & LENDLE_F_ICONST) && nodes[n->a].ival < 0 &&
      nodes[n->a].ival != F->self->ok_k) {
    char buf[32];
    snprintf(buf, sizeof buf, "%lld", (long long)nodes[n->a].ival);
    err(F, n->loc, LENDLE_D_StatusConvention, 2, F->tu->strs[F->fn->name], buf);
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
      err(F, n->loc, LENDLE_D_ReturnOwnNeedsOwn, 1, F->tu->strs[F->fn->name], NULL);
    struct dest d = {DEST_RETURN, -1};
    flow_own(F, S, &v, d, n->loc);
    return;
  }
  if (ann_own(&r)) {
    // The contract's promise about the memory (sig->ret_mem), which
    // callers rely on: fresh memory's owned fields hold nothing (alloc_like,
    // or 'void *own', which callers take for fresh memory when they gave
    // it no owner); zeroed memory is zero (zalloc_like).
    bool void_ret = void_own(F, F->tu->sigs[F->fn->sig].ret);
    if (F->reporting && (self->ret_mem == RM_FRESH || self->ret_mem == RM_ZEROED || void_ret) &&
        v.has_place && ann_own(&v.ann) && !v.ann.is_array && v.ann.rec >= 0 &&
        rec_has_own(F, v.ann.rec, 0)) {
      int32_t held = field_with(F, S, p_deref(F, v.place), v.ann.rec,
                                self->ret_mem == RM_ZEROED ? INIT | UNKNOWN | MOVED | FREED | UNINIT
                                                           : INIT | UNKNOWN, 0);
      if (held >= 0 && void_ret)
        err(F, n->loc, LENDLE_D_VoidOwnFields, 2, place_name(F, v.place), place_name(F, held));
      else if (held >= 0 && self->ret_mem == RM_FRESH)
        err(F, n->loc, LENDLE_D_AllocFields, 2, F->tu->strs[F->fn->name], "alloc_like");
      else if (held >= 0)
        err(F, n->loc, LENDLE_D_ZallocNotZero, 1, F->tu->strs[F->fn->name], NULL);
    }
    if (F->reporting && self->ret_mem == RM_ZEROED && v.k != V_NULL && !v.zeroed &&
        !(v.has_place && p_depth(F, v.place) == 0 && !v.derived &&
          ivec_has_sorted(&S->zeroed, v.place)))
      err(F, n->loc, LENDLE_D_ZallocNotZero, 1, F->tu->strs[F->fn->name], NULL);
    struct dest d = {DEST_RETURN, -1};
    F->moving_fresh = self->ret_mem == RM_FRESH || self->ret_mem == RM_ZEROED || void_ret;
    // ref(return) out-parameters: what they point to must be inside what
    // is returned, which goes to the caller with them
    uint32_t skip0 = F->scope_skip.n;
    if (F->retout.n) {
      check_retout(F, S, &v, n->loc);
      for (uint32_t i = 0; i < F->retout.n; i++)
        ivec_push(F->A, &F->scope_skip, F->retout.v[i] * 2 + 1);
    }
    flow_own(F, S, &v, d, n->loc);
    F->scope_skip.n = skip0;
    F->moving_fresh = false;
    // struct LT(lexer, a) *own: what the object holds must live for 'a
    if (self->rargs.n)
      check_return_loans(F, v.inner, self->rargs.v, self->rargs.n, n->loc, true);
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
    check_return_loans(F, ls, &rlt, 1, n->loc, true);
    return;
  }
  if (struct_owns(F, &r))
    move_struct(F, S, &v, -1, r.rec, n->loc);
  const struct iset *ls = iset_union(F->A, v.inner, v.outer);
  if (self->rargs.n) {
    check_return_loans(F, ls, self->rargs.v, self->rargs.n, n->loc, true);
  } else if (r.rec >= 0 && !r.is_ptr && !r.is_array) {
    // a struct with no lifetimes (a system struct's unannotated pointers)
    // can't take this function's locals out with it
    const struct iset *locals = NULL;
    for (uint32_t k = 0; k < iset_size(ls); k++) {
      struct loan L = F->loans[ls->v[k]];
      if (L.param < 0 && L.region < 0 && L.place >= 0 && !is_param(F, p_root(F, L.place)) &&
          !p_has_deref(F, L.place))
        locals = iset_add(F->A, locals, ls->v[k]);
    }
    check_return_loans(F, locals, NULL, 0, n->loc, true);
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
  const struct lendle_node *n = &F->nodes[e];
  struct LT(absval, r) b = val(F, n->a);
  struct ann ba = node_ann(F, n->a);
  if (!b.own_struct || ba.rec < 0 || ba.is_ptr)
    return;
  const struct lendle_record *R = &F->tu->records[ba.rec];
  if (!R->has_def || R->is_union)
    return;
  bool others = false;
  for (uint32_t i = 0; i < R->fields.n; i++) {
    int32_t f = R->fields.v[i];
    struct ann fa = type_ann(F, F->tu->fields[f].type);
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
  const struct lendle_node *n = &F->nodes[e];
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
  const struct lendle_node *nodes = F->nodes;
  const struct iset *saved = F->held, *saved_own = F->held_own;
  lendle_loc saved_loc = F->held_loc;
  const struct iset *h = NULL, *mine = NULL;
  lendle_loc at = nodes[e].loc;
  // its own arguments
  for (uint32_t i = 0; 2 * i < nodes[e].list.n; i++) {
    struct LT(absval, r) w = val(F, nodes[e].list.v[2 * i]);
    mine = iset_union(F->A, mine, w.outer);
  }
  // the arguments before it in the calls it is an argument of
  for (int32_t x = e; F->call_parent[x] >= 0; x = F->call_parent[x]) {
    int32_t c = F->call_parent[x];
    for (uint32_t j = 0; j < F->call_arg[x]; j++) {
      struct LT(absval, r) w = val(F, nodes[c].list.v[2 * j]);
      if (iset_size(w.outer))
        at = nodes[c].loc;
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
  const struct lendle_node *nodes = F->nodes;
  const struct lendle_node *n = &nodes[e];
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
        if (nodes[n->a].kind == LENDLE_N_STRING)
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
        if (storage_node(&nodes[n->a])) {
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
      v = val(F, (nodes[n->a].flags & LENDLE_F_PTR) ? n->a : n->b);
      v.derived = true;
    } else {
      if (n->op == LENDLE_B_EQ || n->op == LENDLE_B_NE) {
        temp_used_up(F, n->a, n->loc);
        temp_used_up(F, n->b, n->loc);
      }
      v.k = V_SCALAR;
      // `failed = f(..) != 0`: the flag carries f's status (find_status_vars)
      if (F->flag_node[e])
        v.status = val(F, (nodes[n->a].flags & LENDLE_F_ICONST) ? n->b : n->a).status;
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
    if (iset_size(a.status) == 1 && iset_size(b.status) == 1 && a.status->v[0] > 0 &&
        b.status->v[0] > 0 && same_pred(F, a.status->v[0], b.status->v[0]))
      v.status = iset_one(F->A, a.status->v[0] < b.status->v[0] ? a.status->v[0] : b.status->v[0]);
    // `rc ? 1 : 0` (constants that fail and succeed as rc does): rc's
    // status as the test read it (the joins since kept its effects
    // pending; see join_into)
    int64_t ka = 0, kb = 0;
    if (n->field >= 0 && const_of(F, n->a, &ka) && const_of(F, n->b, &kb)) {
      const struct iset *ts = val(F, n->field).status;
      if (iset_size(ts) == 1 && ts->v[0] > 0) {
        int32_t site = ts->v[0];
        const struct LT(sig, r) *cs = site_sig(F, site);
        struct rset P = rel_set(cs->ok_rel, cs->ok_k);
        uint8_t ot = outcome(rel_set(LENDLE_REL_NE, 0), P), of = outcome(rel_set(LENDLE_REL_EQ, 0), P);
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
      struct LT(absval, r) x = val(F, n->list.v[i]);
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
  if (F->rawn && F->rawn[e] && !v.rawp && v.k != V_NULL) {
    v.rawp = true;
    v.outer = v.inner = NULL;
  }
  F->vals[e] = v;
  F->has_val[e] = 1;
}

lifetimes(r) static void access_dead(struct LT(fa, r) *F,
                                     const struct LT(state, r) *S, int32_t p, lendle_loc loc) {
  if (!F->reporting)
    return;
  uint32_t n = in_scope(F, S);
  for (uint32_t i = 0; i < n; i++) {
    struct loan L = F->loans[F->scope_loan.v[i]];
    int32_t holder = F->scope_var.v[i];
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
  const struct lendle_var *vars = F->vars;
  via_forget(F, S, v);
  bool saved = F->reporting;
  // (declared in unsafe code and ending there; a variable an unsafe
  // statement declares lives on in checked code: `unsafe T *own o = r;`)
  if (F->reporting && diag_unchecked(F->D, vars[v].loc) && (!loc || diag_unchecked(F->D, loc)))
    F->reporting = false;
  struct ann a = var_ann(F, v);
  if (ann_own(&a) && !a.is_array) {
    struct owninfo o = lookup_own(F, S, v);
    if (o.bits & INIT) {
      bool maybe = o.bits & (MOVED | FREED); // null on other paths: still a leak
      if (err(F, loc, maybe ? LENDLE_D_LeakMaybe : LENDLE_D_Leak, 1, var_name(F, v), NULL))
        note(F, vars[v].loc, LENDLE_N_DeclaredHere, 1, var_name(F, v));
    }
  }
  // owned fields of a local struct value (each of them: b11)
  bool noted = false;
  for (uint32_t i = 0; i < S->owned.n; i++) {
    int32_t op = ord_place(F, S->owned.v[i].ord);
    if (p_root(F, op) != v || p_depth(F, op) == 0 || p_has_deref(F, op))
      continue;
    uint8_t ob = S->owned.v[i].bits;
    if ((F->places[op].loose ? none_released(ob, INIT) : (ob & INIT)) &&
        err(F, loc, LENDLE_D_Leak, 1, place_name(F, op), NULL) && !noted) {
      note(F, vars[v].loc, LENDLE_N_DeclaredHere, 1, var_name(F, v));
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
  const struct lendle_var *vars = F->vars;
  bool hit = false;
  uint8_t self = ef->self[side], post = ef->post[side];
  if (self == POST_TAKEN) {
    // an owned parameter is consumed
    struct owninfo o = lookup_own(F, S, p);
    if (o.bits & INIT)
      if ((hit = err(F, loc, LENDLE_D_LeakParam, 1, var_name(F, p), NULL)))
        note(F, vars[p].loc, LENDLE_N_DeclaredHere, 1, var_name(F, p));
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
        note(F, vars[p].loc, LENDLE_N_DeclaredHere, 1, var_name(F, p));
    }
    // *out is set (or null) before returning
    if (ef->pre == PRE_EMPTY && ef->out && (lookup_own(F, S, d).bits & UNINIT))
      if ((hit = err(F, loc, LENDLE_D_UninitAtReturn, 2, place_name(F, d), var_name(F, p))))
        note(F, vars[p].loc, LENDLE_N_DeclaredHere, 1, var_name(F, p));
    break;
  case POST_RELEASED:
    // every owned field it reaches is freed, moved out or null
    if (fields) {
      int32_t f = field_with(F, S, d, a->rec, INIT, 0);
      if (f >= 0 &&
          (hit = err(F, loc, LENDLE_D_DropAtReturn, 2, place_name(F, f), var_name(F, p))))
        note(F, vars[p].loc, LENDLE_N_DeclaredHere, 1, var_name(F, p));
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
        note(F, vars[p].loc, LENDLE_N_DeclaredHere, 1, var_name(F, p));
    } else if (g >= 0) {
      struct owninfo o = lookup_own(F, S, g);
      if ((hit = err(F, loc, LENDLE_D_ClearNotNull, 2, place_name(F, g), var_name(F, p))) && o.where)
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
  const struct lendle_node *nodes = F->nodes;
  const struct lendle_var *vars = F->vars;
  const struct lendle_block *bb = &fn->blocks[b];
  lendle_loc loc = 0;
  for (uint32_t i = bb->nelems; i-- > 0;)
    if (bb->elems[i].kind == LENDLE_E_STMT && nodes[bb->elems[i].node].kind == LENDLE_N_RETURN) {
      loc = bb->elems[i].loc;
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
    int32_t ro = F->ret_out[b];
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
    int32_t p = fn->params.v[i];
    if (F->repointed[p])
      continue; // (an error where it is pointed elsewhere)
    struct ann a = var_ann(F, p);
    // a struct passed by value goes away here, and the borrows it holds
    // with it, as a local's at its scope end (h72)
    if (!a.is_ptr && !a.is_array && a.rec >= 0)
      check_moved_through(F, S, p, loc);
    const struct effect *ef = &F->self->eff[i];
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
    struct ownent o = S->owned.v[i];
    int32_t op = ord_place(F, o.ord);
    int32_t root = p_root(F, op);
    // owned fields of a struct parameter passed by value
    if (is_param(F, root) && p_depth(F, op) > 0 && !p_has_deref(F, op) &&
        (F->places[op].loose ? none_released(o.bits, INIT) : (o.bits & INIT))) {
      if (err(F, loc, LENDLE_D_LeakParam, 1, place_name(F, op), NULL))
        note(F, vars[root].loc, LENDLE_N_DeclaredHere, 1, var_name(F, root));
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
    if (err(F, (lendle_loc)F->region_locs.v[S->regions.v[S->regions.n - 1]],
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
  const struct lendle_block *bb = &F->blocks[b];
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
    if (isNull && iset_size(t) == 1 && (lookup_own(F, S, t->v[0]).bits & MOVED)) {
      erase_sub(F, S, t->v[0]);
      set_own(F, S, t->v[0], NUL, 0);
    }
  } else if (ann_borrow(&a) && p_depth(F, p) == 0) {
    // a borrow holding an owned pointer's value (cur = p; if (!cur) ...)
    const struct iset *t = vm_get(&S->same, p);
    if (iset_size(t) == 1)
      refine_own(F, S, t->v[0], isNull);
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
  if (bb->case_kind) {
    uint8_t kind = bb->case_kind[succ];
    if (kind == 1)
      return outcome(rel_set(LENDLE_REL_EQ, bb->case_k[succ]), P);
    if (kind != 2 || (prel != LENDLE_REL_EQ && prel != LENDLE_REL_NE))
      return OUT_UNKNOWN;
    // default: none of the cases, so not pk if that is one of them
    for (uint32_t j = 0; j < bb->succs.n; j++)
      if (bb->case_kind[j] == 1 && bb->case_k[j] == pk)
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
  if (bb->case_kind) {
    uint8_t kind = bb->case_kind[succ];
    if (kind == 1)
      return bb->case_k[succ] == k;
    if (kind != 2)
      return true;
    for (uint32_t j = 0; j < bb->succs.n; j++)
      if (bb->case_kind[j] == 1 && bb->case_k[j] == k)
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
  while (e >= 0 && (F->nodes[e].kind == LENDLE_N_ICAST || F->nodes[e].kind == LENDLE_N_FULL))
    e = F->nodes[e].a;
  if (e < 0)
    return false;
  const struct lendle_node *n = &F->nodes[e];
  if (n->kind == LENDLE_N_COND)
    return status_call(F, n->a) || status_call(F, n->b);
  return n->kind == LENDLE_N_CALL && n->sig >= 0 && F->sigs[n->sig].status;
}

#define FLAG_MIXED 255

// `f(..) != K` (or ==, either way round, through casts) with f a call with
// status-correlated effects: the comparison node, else -1. *rel and *k say
// what a true value means for the status.
lifetimes(r) static int32_t flag_test(const struct LT(fa, r) *F, int32_t e, uint8_t *rel,
                                      int64_t *k) {
  while (e >= 0 && (F->nodes[e].kind == LENDLE_N_ICAST || F->nodes[e].kind == LENDLE_N_FULL))
    e = F->nodes[e].a;
  if (e < 0)
    return -1;
  const struct lendle_node *n = &F->nodes[e];
  if (n->kind != LENDLE_N_BINARY || (n->op != LENDLE_B_EQ && n->op != LENDLE_B_NE) ||
      n->a < 0 || n->b < 0)
    return -1;
  int32_t c = n->a, kn = n->b;
  if (!(F->nodes[kn].flags & LENDLE_F_ICONST)) {
    c = n->b;
    kn = n->a;
  }
  if (!(F->nodes[kn].flags & LENDLE_F_ICONST) || !status_call(F, c))
    return -1;
  *rel = n->op == LENDLE_B_EQ ? LENDLE_REL_EQ : LENDLE_REL_NE;
  *k = F->nodes[kn].ival;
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
    if (t >= 0 && F->flag_rel[v] != FLAG_MIXED)
      F->flag_node[t] = 1;
    return;
  }
  if (t < 0 && !status_call(F, x))
    return;
  F->stvar[v] = 1;
  uint8_t now = t >= 0 ? rel : FLAG_PLAIN;
  if (F->flag_rel[v] == 0) {
    F->flag_rel[v] = now;
    F->flag_k[v] = k;
  } else if (F->flag_rel[v] != now || F->flag_k[v] != k) {
    F->flag_rel[v] = FLAG_MIXED;
  }
}

// What parameter variable V must leave in what it points to at each
// return ("uninit", "drop", "clear"), or NULL: a contract about the
// caller's object.
lifetimes(r) static const char *ref(static) repoint_obligation(const struct LT(fa, r) *F, int32_t v) {
  if (v < 0 || !is_param(F, v))
    return NULL;
  int32_t i = F->vars[v].param;
  if (i < 0 || (uint32_t)i >= F->self->np)
    return NULL;
  const struct effect *ef = &F->self->eff[i];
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
  const struct lendle_node *n = &F->nodes[e];
  int32_t v = -1;
  if (n->kind == LENDLE_N_INDEX && (n->flags2 & LENDLE_F2_INDEXED))
    v = value_place(F, n->a);
  else if (n->kind == LENDLE_N_BINARY && n->op == LENDLE_B_ADDITIVE && (n->flags & LENDLE_F_PTR))
    v = value_place(F, e);
  return v >= 0 && v < (int32_t)F->fn->nvars && is_param(F, v) ? v : -1;
}

// The parameters with an exit obligation that the body assigns, steps
// (p++) or adds to (p + i, p[i]).
lifetimes(r) static void find_repointed(struct LT(fa, r) *F) {
  for (uint32_t e = 0; e < F->fn->nnodes; e++) {
    const struct lendle_node *n = &F->nodes[e];
    bool w = (n->kind == LENDLE_N_BINARY && (n->op == LENDLE_B_ASSIGN || n->op == LENDLE_B_COMPOUND)) ||
             (n->kind == LENDLE_N_UNARY && n->op == LENDLE_U_INCDEC);
    int32_t v = -1;
    if (w && n->a >= 0 && F->nodes[n->a].kind == LENDLE_N_VAR)
      v = F->nodes[n->a].var;
    else
      v = elem_param(F, (int32_t)e);
    if (v >= 0 && repoint_obligation(F, v))
      F->repointed[v] = 1;
  }
}

// The pointer place whose value expression E is (through casts, `,`,
// arithmetic, `p++` and `p = q`), or -1.
lifetimes(r) static int32_t value_place(struct LT(fa, r) *F, int32_t e) {
  const struct lendle_node *nodes = F->nodes;
  for (int d = 0; e >= 0 && d < 32; d++) {
    const struct lendle_node *n = &nodes[e];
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
    } else if (n->kind == LENDLE_N_BINARY && n->op == LENDLE_B_ADDITIVE && (n->flags & LENDLE_F_PTR)) {
      e = (nodes[n->a].flags & LENDLE_F_PTR) ? n->a : n->b;
    } else if ((n->kind == LENDLE_N_UNARY && n->op == LENDLE_U_INCDEC) ||
               (n->kind == LENDLE_N_BINARY && n->op == LENDLE_B_ASSIGN)) {
      return place_of(F, NULL, n->a);
    } else if (n->kind == LENDLE_N_CALL && n->sig >= 0 && F->sigs[n->sig].builtin == B_REALLOC &&
               F->sigs[n->sig].take >= 0 && (uint32_t)F->sigs[n->sig].take < n->list.n / 2) {
      e = n->list.v[2 * F->sigs[n->sig].take]; // realloc(p, n): the same array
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
  const struct lendle_node *nodes = F->nodes;
  const struct lendle_type *types = F->tu->types;
  struct LT(ivec, r) marks = {NULL, 0, 0}, edges = {NULL, 0, 0};
  // container_of, `(struct item *)((char *)p - offsetof(struct item, link))`:
  // a byte offset of another type cast to a struct pointer names one
  // object, not an element (k12)
  bool *one = NULL;
  for (uint32_t e = 0; e < F->fn->nnodes; e++) {
    const struct lendle_node *n = &nodes[e];
    if (n->kind != LENDLE_N_ECAST || n->type < 0 || !types[n->type].is_ptr ||
        types[n->type].rec < 0 || n->a < 0)
      continue;
    int32_t a = n->a;
    while (a >= 0 && (nodes[a].kind == LENDLE_N_FULL ||
                      (nodes[a].kind == LENDLE_N_ICAST && nodes[a].op == LENDLE_C_NOOP)))
      a = nodes[a].a;
    if (a < 0 || nodes[a].kind != LENDLE_N_BINARY || nodes[a].op != LENDLE_B_ADDITIVE ||
        !(nodes[a].flags & LENDLE_F_PTR) || nodes[a].type < 0)
      continue;
    lendle_id pt = types[nodes[a].type].pointee;
    if (pt < 0 || types[pt].is_ptr || types[pt].rec == types[n->type].rec)
      continue;
    if (!one)
      one = arena_zalloc(F->A, F->fn->nnodes);
    one[a] = true;
  }
  for (uint32_t e = 0; e < F->fn->nnodes; e++) {
    const struct lendle_node *n = &nodes[e];
    int32_t m = -1;
    if (one && one[e])
      continue;
    if (n->kind == LENDLE_N_INDEX && (n->flags2 & LENDLE_F2_INDEXED) && n->a >= 0 &&
        !(nodes[n->a].kind == LENDLE_N_ICAST && nodes[n->a].op == LENDLE_C_DECAY))
      m = value_place(F, n->a);
    else if (n->kind == LENDLE_N_BINARY && n->op == LENDLE_B_ADDITIVE && (n->flags & LENDLE_F_PTR))
      m = value_place(F, e);
    else if ((n->kind == LENDLE_N_UNARY && n->op == LENDLE_U_INCDEC && (n->flags & LENDLE_F_PTR)) ||
             (n->kind == LENDLE_N_BINARY && n->op == LENDLE_B_COMPOUND && (n->flags & LENDLE_F_PTR)))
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
        int32_t var = n->list.v[i], init = n->list.v[i + 1];
        lendle_id t = F->vars[var].type;
        if (init < 0 || t < 0 || !F->tu->types[t].is_ptr || F->tu->types[t].is_array)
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
    F->places[marks.v[i]].arr = true;
  for (bool changed = true; changed;) {
    changed = false;
    for (uint32_t i = 0; i + 1 < edges.n; i += 2) {
      int32_t a = edges.v[i], b = edges.v[i + 1];
      if (F->places[a].arr != F->places[b].arr) {
        F->places[a].arr = F->places[b].arr = true;
        changed = true;
      }
    }
  }
  // (places made so far took their flags before the marks: parents come
  // first, so one pass in order sets them again)
  for (uint32_t i = F->fn->nvars; i < F->nplaces; i++)
    elem_flags(F, (int32_t)i);
}

// The variables something in which has its address taken (&w, &w.h,
// an array decaying): a callee may reach them through some other pointer.
lifetimes(r) static void find_escaped(struct LT(fa, r) *F) {
  const struct lendle_node *nodes = F->nodes;
  for (uint32_t e = 0; e < F->fn->nnodes; e++) {
    const struct lendle_node *n = &nodes[e];
    if (n->a < 0 || !((n->kind == LENDLE_N_UNARY && n->op == LENDLE_U_ADDR) ||
                      (n->kind == LENDLE_N_ICAST && n->op == LENDLE_C_DECAY)))
      continue;
    int32_t p = place_of(F, NULL, n->a);
    if (p >= 0)
      F->escaped[p_root(F, p)] = 1;
  }
}

// Node E assigns, steps or adds to a parameter variable with an exit
// obligation.
lifetimes(r) static void repoint_check(struct LT(fa, r) *F, int32_t e) {
  const struct lendle_node *n = &F->nodes[e];
  int32_t v = elem_param(F, e);
  if (v < 0 && n->a >= 0 && F->nodes[n->a].kind == LENDLE_N_VAR &&
      !(n->kind == LENDLE_N_BINARY && n->op == LENDLE_B_ADDITIVE))
    v = F->nodes[n->a].var;
  if (v >= 0 && F->repointed[v])
    err(F, n->loc, LENDLE_D_RepointedParam, 2, var_name(F, v), repoint_obligation(F, v));
}

// The status variables: locals assigned such a call's result, and, in a
// function with a status of its own, the locals it returns (so a constant
// kept in one says which outcome the return is). Only these keep a constant
// as their status; elsewhere a constant would just weigh down the states.
lifetimes(r) static void find_status_vars(struct LT(fa, r) *F) {
  for (int pass = 0; pass < 2; pass++)
    for (uint32_t e = 0; e < F->fn->nnodes; e++) {
      const struct lendle_node *n = &F->nodes[e];
      if (pass == 0 && n->kind == LENDLE_N_RETURN && F->self->status && n->a >= 0) {
        int32_t r = n->a;
        while (r >= 0 && (F->nodes[r].kind == LENDLE_N_ICAST || F->nodes[r].kind == LENDLE_N_FULL))
          r = F->nodes[r].a;
        if (r >= 0 && F->nodes[r].kind == LENDLE_N_VAR && F->nodes[r].var >= 0)
          F->stvar[F->nodes[r].var] = 1;
      }
      if (n->kind == LENDLE_N_BINARY && n->op == LENDLE_B_ASSIGN && n->a >= 0 &&
          F->nodes[n->a].kind == LENDLE_N_VAR && F->nodes[n->a].var >= 0)
        status_var_store(F, F->nodes[n->a].var, n->b, pass == 1);
      if (n->kind == LENDLE_N_DECL)
        for (uint32_t i = 0; i + 1 < n->list.n; i += 2)
          if (n->list.v[i] >= 0)
            status_var_store(F, n->list.v[i], n->list.v[i + 1], pass == 1);
    }
  // only a variable that always holds the same test is read as a flag
  for (uint32_t v = 0; v < F->fn->nvars; v++)
    if (F->flag_rel[v] == FLAG_PLAIN || F->flag_rel[v] == FLAG_MIXED)
      F->flag_rel[v] = 0;
}

// The effects of call site SITE as they are when it succeeded (failed).
lifetimes(r) static void apply_site(struct LT(fa, r) *F, struct LT(state, r) *S, int32_t site,
                                    uint8_t out) {
  for (uint32_t i = S->stl.n; i-- > 0;) {
    const struct iset *t = S->stl.v[i].s;
    if (!iset_has(t, -site))
      continue;
    int32_t v = S->stl.v[i].var, odd = out == OUT_OK ? 0 : 1;
    const struct iset *ls = vm_get(&S->outer, v);
    const struct iset *keep = NULL;
    for (uint32_t k = 0; k < iset_size(ls); k++)
      if (!iset_has(t, ls->v[k] * 2 + odd))
        keep = iset_add(F->A, keep, ls->v[k]);
    vm_set(F->A, &S->outer, v, keep);
    vm_erase(&S->stl, v);
  }
  for (uint32_t i = 0; i < S->owned.n; i++) {
    struct ownent *o = &S->owned.v[i];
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
  if (var < 0 || !F->flag_rel[var])
    return edge_outcome(bb, succ, prel, pk);
  if (bb->case_kind || bb->succs.n != 2 || bb->cond_rel == LENDLE_REL_NONE)
    return OUT_UNKNOWN;
  uint8_t rel = succ == 0 ? bb->cond_rel : neg_rel(bb->cond_rel);
  uint8_t truth = outcome(rel_set(rel, bb->cond_k), rel_set(LENDLE_REL_NE, 0));
  if (truth == OUT_UNKNOWN)
    return OUT_UNKNOWN;
  uint8_t frel = truth == OUT_OK ? F->flag_rel[var] : neg_rel(F->flag_rel[var]);
  return status_outcome(rel_set(frel, F->flag_k[var]), prel, pk);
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
  const struct lendle_block *bb = &F->blocks[b];
  if (bb->cond_node < 0)
    return;
  const struct lendle_node *cn = &F->nodes[bb->cond_node];
  const struct iset *st = NULL;
  int32_t var = -1;
  if (cn->kind == LENDLE_N_VAR) {
    if (cn->var < 0 || !F->vars[cn->var].local || F->vars[cn->var].addr_taken)
      return;
    var = cn->var;
    st = vm_get(&S->status, var);
  } else {
    st = val(F, bb->cond_node).status;
  }
  if (var >= 0 && F->self->status && !F->flag_rel[var]) {
    uint8_t o = edge_outcome(bb, succ, F->self->ok_rel, F->self->ok_k);
    if (o)
      vm_set(F->A, &S->okv, var, iset_one(F->A, o));
  }
  // a constant, or an outcome decided under the same test: an edge the
  // test can't take isn't taken (so `rc = 0; while (!rc) ...` doesn't
  // carry its first pass's rc along the failure edge)
  if (iset_size(st) == 1 && is_konst(st->v[0])) {
    if (!konst_edge(bb, succ, konst_val(st->v[0])))
      S->reached = false;
    return;
  }
  if (iset_size(st) == 1 && is_decided(st->v[0])) {
    int32_t ds = decided_site(st->v[0]);
    const struct LT(sig, r) *dsig = site_sig(F, ds);
    uint8_t eo = var_edge_outcome(F, bb, succ, var, dsig->ok_rel, dsig->ok_k);
    if (eo && eo != decided_out(st->v[0]))
      S->reached = false;
    return;
  }
  if (iset_size(st) != 1 || st->v[0] <= 0)
    return;
  int32_t site = st->v[0];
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
lifetimes(r) static int32_t tie_loan(struct LT(fa, r) *F, uint32_t i, int32_t t, int which, bool mut) {
  int32_t tv = F->fn->params.v[t];
  int32_t pv = F->fn->params.v[i];
  return mk_loan(F, -16 - (int32_t)i * 4 - which, F->vars[pv].loc, p_deref(F, tv), mut);
}

// What parameter i points to is a mutable borrow (T *mut(bk) *pp).
lifetimes(r) static bool inner_mut(const struct LT(fa, r) *F, uint32_t i) {
  lendle_id t = F->tu->sigs[F->fn->sig].params.v[i];
  lendle_id pt = t >= 0 ? F->tu->types[t].pointee : -1;
  return pt >= 0 && F->tu->types[pt].kind == LENDLE_PK_MUT;
}

lifetimes(r) static void entry_state(struct LT(fa, r) *F, struct LT(state, r) *S) {
  const struct lendle_fn *fn = F->fn;
  const struct LT(sig, r) *self = F->self;
  state_clear(S);
  S->reached = true;
  for (uint32_t i = 0; i < fn->params.n; i++) {
    int32_t p = fn->params.v[i];
    struct ann a = var_ann(F, p);
    if (ann_own(&a))
      set_own(F, S, p, INIT, 0);
    // the contract's precondition (struct effect): T *uninit p's owned
    // fields hold nothing yet, nor does *out of T *own *uninit out
    const struct effect *ef = i < self->np ? &self->eff[i] : NULL;
    if (ef && ef->pre == PRE_EMPTY && a.rec >= 0)
      ivec_insert_sorted(F->A, &S->fresh, p);
    if (ef && ef->pre == PRE_EMPTY && ef->out)
      set_own(F, S, p_deref(F, p), UNINIT, 0);
    if (struct_owns(F, &a))
      set_fields(F, S, p, a.rec, INIT, 0, 0, false);
    // (no placeholder for what an owned parameter owns: nothing borrowed
    // from it leaves this function, so no lifetime needs to say how long)
    if (ann_borrow(&a) && i < self->np && !lt_ownp(self->plt[i]))
      lunion(F, &S->outer, p, iset_one(F->A, mk_param_loan(F, p, self->plt[i])));
    if (i < self->np)
      for (uint32_t j = 0; j < self->pargs[i].n; j++)
        if (!lt_ownp(self->pargs[i].v[j]))
          lunion(F, &S->inner, p, iset_one(F->A, mk_param_loan(F, p, self->pargs[i].v[j])));
    // T *ref(a) *out: what *out points to has lifetime a
    if (i < self->np && self->ilt[i] != LT_NONE && !lt_ownp(self->ilt[i]))
      lunion(F, &S->inner, p, iset_one(F->A, mk_param_loan(F, p, self->ilt[i])));
    // tied to another parameter (ref(bk)): a borrow of what that one points
    // to, as `p = &bk[0]` in the body would be (Rust's reborrow &*bk), so
    // writing, moving, freeing or reallocating bk while p is in use is an
    // error here, as it is at the caller
    if (i < self->np) {
      if (self->tie[i] >= 0)
        lunion(F, &S->outer, p, iset_one(F->A, tie_loan(F, i, self->tie[i], 0, a.kind == LENDLE_PK_MUT)));
      if (self->itie[i] >= 0)
        lunion(F, &S->inner, p, iset_one(F->A, tie_loan(F, i, self->itie[i], 1, inner_mut(F, i))));
      if (self->atie[i] >= 0)
        lunion(F, &S->inner, p, iset_one(F->A, tie_loan(F, i, self->atie[i], 2, false)));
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
    int32_t op = ord_place(F, S->owned.v[i].ord);
    int32_t v = p_root(F, op);
    // (a variable whose address is taken may still be reached through a
    // borrow a temporary holds: c ? &a : &b as an argument)
    if (is_param(F, v) || live_in_has(F, b, v) || (S->owned.v[i].bits & INIT) ||
        F->vars[v].addr_taken ||
        ((S->owned.v[i].bits & (MOVED | FREED)) && moved_through(F, S, op)))
      F->var_stamp[v] = F->vstamp;
  }
  for (uint32_t i = S->same.n; i-- > 0;)
    if (!live_in_has(F, b, S->same.v[i].var))
      vm_erase(&S->same, S->same.v[i].var);
  // a dead status variable that has held a call's status keeps what it
  // says while that is one thing: the joins after its last test need it
  // to keep the paths' effects apart (see join_into)
  for (uint32_t i = S->status.n; i-- > 0;)
    if (!live_in_has(F, b, S->status.v[i].var) &&
        !(F->stvar[S->status.v[i].var] && iset_size(S->status.v[i].s) == 1 &&
          S->status.v[i].s->v[0] != 0))
      vm_erase(&S->status, S->status.v[i].var);
  for (uint32_t i = S->okv.n; i-- > 0;)
    if (!live_in_has(F, b, S->okv.v[i].var))
      vm_erase(&S->okv, S->okv.v[i].var);
  for (uint32_t i = S->stl.n; i-- > 0;)
    if (!live_in_has(F, b, S->stl.v[i].var))
      vm_erase(&S->stl, S->stl.v[i].var);
  struct LT(vmap, r) *mut(_) maps[4] = {&S->outer, &S->inner, &S->marks, &S->alias};
  for (int m = 0; m < 4; m++) {
    struct LT(vmap, r) *vm = maps[m];
    uint32_t k = 0;
    for (uint32_t i = 0; i < vm->n; i++)
      if (m == 3 ? live_in_has(F, b, p_root(F, vm->v[i].var)) ||
                       F->var_stamp[p_root(F, vm->v[i].var)] == F->vstamp
                 : live_in_has(F, b, vm->v[i].var) || (m == 1 && is_retout(F, vm->v[i].var)))
        vm->v[k++] = vm->v[i];
    vm->n = k;
  }
  uint32_t k = 0;
  for (uint32_t i = 0; i < S->owned.n; i++)
    if (F->var_stamp[p_root(F, ord_place(F, S->owned.v[i].ord))] == F->vstamp)
      S->owned.v[k++] = S->owned.v[i];
  S->owned.n = k;
  k = 0;
  for (uint32_t i = 0; i < S->fresh.n; i++) {
    int32_t v = S->fresh.v[i];
    if (live_in_has(F, b, v) || F->var_stamp[v] == F->vstamp || is_param(F, v))
      S->fresh.v[k++] = v;
  }
  S->fresh.n = k;
  k = 0;
  for (uint32_t i = 0; i < S->zeroed.n; i++)
    if (live_in_has(F, b, S->zeroed.v[i]))
      S->zeroed.v[k++] = S->zeroed.v[i];
  S->zeroed.n = k;
}

lifetimes(r) static void run_block(struct LT(fa, r) *F, struct LT(state, r) *S,
                                   int32_t b, bool rep) {
  const struct lendle_block *bb = &F->blocks[b];
  prune(F, S, b);
  F->reporting = rep;
  uint32_t e0 = F->estart[b], ne = bb->nelems, nw = F->nwords;
  // Live-after sets for each element: one backward walk records what each
  // step changed, then the forward walk undoes those changes in turn.
  int32_t *undoDef = NULL;
  int32_t *undoAdd = NULL;
  if (rep) {
    undoDef = arena_alloc(F->A, (ne + 1) * sizeof(int32_t));
    undoAdd = arena_alloc(F->A, (ne + 1) * sizeof(int32_t));
    memcpy(F->cur, &F->live_out[(size_t)b * nw], nw * sizeof(uint64_t));
    for (uint32_t i = ne; i-- > 0;) {
      undoDef[i] = undoAdd[i] = -1;
      int32_t d = F->def_var[e0 + i], g = F->gen_var[e0 + i];
      if (d >= 0 && bit_test(F->cur, (uint32_t)d)) {
        undoDef[i] = d;
        bit_reset(F->cur, (uint32_t)d);
      }
      if (g >= 0 && !bit_test(F->cur, (uint32_t)g)) {
        undoAdd[i] = g;
        bit_set(F->cur, (uint32_t)g);
      }
    }
  }
  F->cur_block = b;
  for (uint32_t i = 0; i < ne; i++) {
    if (rep) {
      if (undoAdd[i] >= 0)
        bit_reset(F->cur, (uint32_t)undoAdd[i]);
      if (undoDef[i] >= 0)
        bit_set(F->cur, (uint32_t)undoDef[i]);
      F->has_live_after = true;
    }
    F->cur_idx = i;
    F->def_cur = F->def_var[e0 + i];
    transfer(F, S, &bb->elems[i]);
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
    const struct ownent *o = &S->owned.v[i];
    fprintf(stderr, " %s=%d", place_name(F, ord_place(F, o->ord)), o->bits);
    if (o->ver) // tagged by a call site: bits on success/failure
      fprintf(stderr, "@%d(%d/%d)", o->ver, o->okb, o->errb);
  }
  for (uint32_t i = 0; i < S->status.n; i++) {
    fprintf(stderr, " %s#{", var_name(F, S->status.v[i].var));
    const struct iset *s = S->status.v[i].s;
    for (uint32_t k = 0; k < iset_size(s); k++)
      fprintf(stderr, "%d,", s->v[k]);
    fprintf(stderr, "}");
  }
  for (uint32_t i = 0; i < S->outer.n; i++) {
    fprintf(stderr, " %s:{", var_name(F, S->outer.v[i].var));
    const struct iset *s = S->outer.v[i].s;
    for (uint32_t k = 0; k < iset_size(s); k++)
      fprintf(stderr, "%d,", s->v[k]);
    fprintf(stderr, "}");
  }
  for (uint32_t i = 0; i < S->inner.n; i++) {
    fprintf(stderr, " %s^{", var_name(F, S->inner.v[i].var));
    const struct iset *s = S->inner.v[i].s;
    for (uint32_t k = 0; k < iset_size(s); k++)
      fprintf(stderr, "%d,", s->v[k]);
    fprintf(stderr, "}");
  }
  fprintf(stderr, " regions=%u\n", S->regions.n);
}

// The edge state slot for (b, its successor number k): duplicate successors
// share the slot of the first.
lifetimes(r) static uint32_t edge_slot(const struct LT(fa, r) *F,
                                       const uint32_t *slot0, int32_t b, uint32_t k) {
  struct lendle_list succs = F->blocks[b].succs;
  for (uint32_t j = 0; j < k; j++)
    if (succs.v[j] == succs.v[k])
      return slot0[b] + j;
  return slot0[b] + k;
}

lifetimes(r) static uint32_t pred_slot(const struct LT(fa, r) *F,
                                       const uint32_t *slot0, int32_t p, int32_t b) {
  struct lendle_list succs = F->blocks[p].succs;
  for (uint32_t j = 0; j < succs.n; j++)
    if (succs.v[j] == b)
      return slot0[p] + j;
  return slot0[p];
}

// The state at the start of block b: the join of its incoming edges.
lifetimes(r) static void in_of(struct LT(fa, r) *F, struct LT(state, r) *in,
                               const struct LT(state, r) *slots,
                               const uint32_t *slot0, int32_t b, bool *mismatch,
                               int32_t *diffMin) {
  double t0 = F->T->profile ? prof_now() : 0;
  if (b == F->fn->entry) {
    entry_state(F, in);
  } else {
    state_clear(in);
    bool first = true;
    uint32_t firstSlot = 0;
    struct lendle_list preds = F->blocks[b].preds;
    for (uint32_t k = 0; k < preds.n; k++) {
      int32_t p = preds.v[k];
      if (p < 0)
        continue;
      uint32_t s = pred_slot(F, slot0, p, b);
      if (!slots[s].reached)
        continue;
      if (first) {
        firstSlot = s;
        first = false;
      } else if (mismatch && !ivec_eq(&slots[firstSlot].regions, &slots[s].regions)) {
        *mismatch = true;
        const struct LT(ivec, r) *ra = &slots[firstSlot].regions;
        const struct LT(ivec, r) *rb = &slots[s].regions;
        for (uint32_t i = 0; i < ra->n; i++) {
          bool inb = false;
          for (uint32_t j = 0; j < rb->n; j++)
            if (rb->v[j] == ra->v[i])
              inb = true;
          if (!inb && (*diffMin < 0 || ra->v[i] < *diffMin))
            *diffMin = ra->v[i];
        }
        for (uint32_t j = 0; j < rb->n; j++) {
          bool ina = false;
          for (uint32_t i = 0; i < ra->n; i++)
            if (ra->v[i] == rb->v[j])
              ina = true;
          if (!ina && (*diffMin < 0 || rb->v[j] < *diffMin))
            *diffMin = rb->v[j];
        }
      }
      join_into(F, in, &slots[s]);
    }
  }
  if (F->T->profile)
    prof_add(P_JOIN, prof_now() - t0);
}

// Push the state at the end of b along its edges; whether any edge
// changed. A successor whose edge changed is marked dirty.
lifetimes(r) static bool propagate(struct LT(fa, r) *F, const struct LT(state, r) *out,
                                   struct LT(state, r) *slots, const uint32_t *slot0,
                                   struct LT(state, r) *es, struct LT(state, r) *j,
                                   int32_t b, uint8_t *dirty) {
  double t0 = F->T->profile ? prof_now() : 0;
  bool changed = false;
  struct lendle_list succs = F->blocks[b].succs;
  for (uint32_t k = 0; k < succs.n; k++) {
    if (succs.v[k] < 0)
      continue;
    state_copy(F->A, es, out);
    refine(F, es, b, k);
    uint32_t s = edge_slot(F, slot0, b, k);
    if (!slots[s].reached) {
      state_swap(&slots[s], es);
      changed = true;
      dirty[succs.v[k]] = 1;
    } else {
      state_copy(F->A, j, &slots[s]);
      if (join_into(F, j, es) && !state_eq(j, &slots[s])) {
        state_swap(&slots[s], j);
        changed = true;
        dirty[succs.v[k]] = 1;
      }
    }
  }
  if (F->T->profile)
    prof_add(P_JOIN, prof_now() - t0);
  return changed;
}

// The children of node e whose values its own evaluation reads.
lifetimes(r) static void push_children(const struct LT(fa, r) *F, struct LT(ivec, r) *stk, int32_t e) {
  const struct lendle_node *n = &F->nodes[e];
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
    if (n->list.v[i] >= 0)
      ivec_push(F->A, stk, n->list.v[i]);
}

// exports[y]: the blocks that read values computed in block y (the arms
// of c ? a : b are evaluated in blocks of their own), so they are re-run
// when y is.
lifetimes(r) static struct LT(ivec, r) *mut(r) compute_exports(struct LT(fa, r) *F) {
  const struct lendle_fn *fn = F->fn;
  const struct arena *A = F->A;
  int32_t *eb = arena_alloc(A, (fn->nnodes + 1) * sizeof(int32_t));
  memset(eb, 0xff, (fn->nnodes + 1) * sizeof(int32_t));
  for (uint32_t b = 0; b < fn->nblocks; b++)
    for (uint32_t i = 0; i < fn->blocks[b].nelems; i++)
      if (fn->blocks[b].elems[i].kind == LENDLE_E_STMT)
        eb[fn->blocks[b].elems[i].node] = (int32_t)b;
  struct LT(ivec, r) *ex = arena_zalloc(A, (fn->nblocks + 1) * sizeof(struct LT(ivec, r)));
  struct LT(ivec, r) stk = {NULL, 0, 0};
  for (uint32_t x = 0; x < fn->nblocks; x++)
    for (uint32_t i = 0; i < fn->blocks[x].nelems; i++) {
      if (fn->blocks[x].elems[i].kind != LENDLE_E_STMT)
        continue;
      stk.n = 0;
      push_children(F, &stk, fn->blocks[x].elems[i].node);
      while (stk.n) {
        int32_t c = stk.v[--stk.n];
        if (eb[c] < 0) {
          push_children(F, &stk, c);
          continue;
        }
        int32_t y = eb[c];
        if (y == (int32_t)x)
          continue;
        bool seen = false;
        for (uint32_t k = 0; k < ex[y].n && !seen; k++)
          seen = ex[y].v[k] == (int32_t)x;
        if (!seen)
          ivec_push(A, &ex[y], (int32_t)x);
      }
    }
  return ex;
}

lifetimes(r) static void dataflow(struct LT(fa, r) *F) {
  const struct lendle_fn *fn = F->fn;
  const struct arena *A = F->A;
  uint32_t *slot0 = arena_alloc(A, (fn->nblocks + 1) * sizeof(uint32_t));
  uint32_t nslots = 0;
  for (uint32_t b = 0; b < fn->nblocks; b++) {
    slot0[b] = nslots;
    nslots += fn->blocks[b].succs.n;
  }
  struct LT(state, r) *slots = arena_zalloc(A, (nslots + 1) * sizeof(struct LT(state, r)));
  struct LT(state, r) S, es, j;
  memset(&S, 0, sizeof S);
  memset(&es, 0, sizeof es);
  memset(&j, 0, sizeof j);

  double t0 = prof_now();
  struct LT(ivec, r) *exports = compute_exports(F);
  // a worklist in reverse post-order: a block is re-run when an incoming
  // edge (or a block whose values it reads) changed
  uint8_t *dirty = arena_alloc(A, fn->nblocks + 1);
  memset(dirty, 1, fn->nblocks + 1);
  bool changed = true;
  // The transfer functions only add (bits, loans), so this settles; the
  // limit is a guard, and hitting it is reported, not silently ignored.
  // A fact can take one sweep per step it travels against the loop's
  // direction, through variables, places (b->f0 = b->f1; ...) or loans,
  // so the limit grows with all three (places and loans as they appear).
  uint32_t iter = 0;
  while (changed && iter++ < 1000 + 4 * fn->nvars + 2 * F->nplaces + F->nloans) {
    changed = false;
    for (uint32_t i = 0; i < F->order.n; i++) {
      int32_t b = F->order.v[i];
      if (!dirty[b])
        continue;
      dirty[b] = 0;
      in_of(F, &S, slots, slot0, b, NULL, NULL);
      if (!S.reached)
        continue;
      run_block(F, &S, b, false);
      propagate(F, &S, slots, slot0, &es, &j, b, dirty);
      for (uint32_t k = 0; k < exports[b].n; k++)
        dirty[exports[b].v[k]] = 1;
    }
    for (uint32_t i = 0; i < F->order.n && !changed; i++)
      changed = dirty[F->order.v[i]];
  }
  double t1 = prof_now();
  if (F->T->profile)
    prof_add(P_FIX, t1 - t0);
  if (changed)
    diag_error(F->D, fn->rbrace, LENDLE_D_GaveUp, 1, F->tu->strs[fn->name], NULL);

  // reporting pass
  int32_t diffMin = -1;
  for (uint32_t i = 0; i < F->order.n; i++) {
    int32_t b = F->order.v[i];
    const struct lendle_block *bb = &fn->blocks[b];
    bool mismatch = false;
    in_of(F, &S, slots, slot0, b, &mismatch, &diffMin);
    if (!S.reached)
      continue;
    if (mismatch && b != fn->exit && !F->reported_mismatch) {
      F->reported_mismatch = true;
      lendle_loc loc = bb->first_loc;
      if (!loc)
        loc = bb->term_loc;
      if (!loc)
        for (uint32_t k = 0; k < bb->preds.n; k++) {
          int32_t p = bb->preds.v[k];
          if (p >= 0 && fn->blocks[p].term_loc) {
            loc = fn->blocks[p].term_loc;
            break;
          }
        }
      F->reporting = true;
      if (err(F, loc, LENDLE_D_RegionMismatch, 0, NULL, NULL) && diffMin >= 0)
        note(F, (lendle_loc)F->region_locs.v[diffMin], LENDLE_N_Info, 1,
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
      if (bb->succs.v[k] != fn->exit || edge_slot(F, slot0, b, k) != slot0[b] + k)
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
lifetimes(r) static bool owned_source(const struct LT(fa, r) *F, int32_t e) {
  while (e >= 0) {
    const struct lendle_node *n = &F->nodes[e];
    if (n->kind == LENDLE_N_CALL)
      return n->sig >= 0 && ann_own(&F->sigs[n->sig].ret);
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
    const struct lendle_node *n = &F->nodes[e];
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
  while (e >= 0 && (F->nodes[e].kind == LENDLE_N_ICAST || F->nodes[e].kind == LENDLE_N_FULL))
    e = F->nodes[e].a;
  if (e < 0 || F->nodes[e].kind != LENDLE_N_VAR || F->nodes[e].var < 0)
    return false;
  const struct lendle_var *v = &F->vars[F->nodes[e].var];
  if (v->param >= 0 && (uint32_t)v->param < F->self->np && v->local)
    return F->self->params[v->param].inner_kind == LENDLE_PK_REF;
  return false;
}

lifetimes(r) static bool shared_source(const struct LT(fa, r) *F, int32_t e) {
  while (e >= 0) {
    const struct lendle_node *n = &F->nodes[e];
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
      const struct LT(sig, r) *sg = &F->sigs[n->sig];
      struct ann r = sg->ret;
      if (r.is_ptr && r.kind == LENDLE_PK_REF)
        return true;
      // strchr, memchr, strstr...: libc takes const char * and hands back
      // char * into it; that is still a shared borrow if the argument was
      if (sg->builtin != B_SEARCH)
        return false;
      for (uint32_t k = 0; k < n->list.n / 2 && k < sg->np; k++)
        if (sg->params[k].is_ptr && sg->params[k].pointee_const &&
            shared_source(F, n->list.v[2 * k]))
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
  const struct lendle_node *n = &F->nodes[e];
  if (n->kind == LENDLE_N_VAR && n->var >= 0)
    return var_ann(F, n->var);
  if (n->kind == LENDLE_N_MEMBER && n->field >= 0)
    return type_ann(F, F->tu->fields[n->field].type);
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
  const struct lendle_node *nodes = F->nodes;
  while (e >= 0) {
    if ((*budget)-- <= 0)
      return true;
    const struct lendle_node *n = &nodes[e];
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
      if (n->op == LENDLE_C_OTHER && n->a >= 0 && (nodes[n->a].flags & LENDLE_F_INT)) {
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
        e = (nodes[n->a].flags & LENDLE_F_PTR) ? n->a : n->b;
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
      return n->sig >= 0 && ann_raw(&F->sigs[n->sig].ret);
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
  const struct lendle_node *nodes = F->nodes;
  if (e < 0 || depth > 16) {
    sb_add(F->A, b, "...");
    return;
  }
  const struct lendle_node *n = &nodes[e];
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
    sb_add(F->A, b, n->field >= 0 ? F->tu->strs[F->tu->fields[n->field].name] : "?");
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
    sb_add(F->A, b, n->sig >= 0 ? F->tu->strs[F->sigs[n->sig].name] : "(*f)");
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
      !(F->nodes[value].flags & LENDLE_F_PTR) || !raw_source(F, value))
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
  const struct lendle_node *nodes = F->nodes;
  while (e >= 0 && (*budget)-- > 0) {
    const struct lendle_node *n = &nodes[e];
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
        e = (nodes[n->a].flags & LENDLE_F_PTR) ? n->a : n->b;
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
      return n->sig >= 0 && F->sigs[n->sig].ret.slot ? F->sigs[n->sig].ret.inner_kind : -1;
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
  const struct lendle_node *nodes = F->nodes;
  struct lendle_list inits = nodes[il].list;
  if (depth > 64)
    return;
  if (a->is_array) {
    struct ann ea = *a;
    ea.is_array = false;
    for (uint32_t i = 0; i < inits.n; i++) {
      if (nodes[inits.v[i]].kind == LENDLE_N_INITLIST)
        raw_init(F, &ea, inits.v[i], loc, depth + 1);
      else
        raw_convert(F, &ea, inits.v[i], nodes[inits.v[i]].loc ? nodes[inits.v[i]].loc : loc);
    }
    return;
  }
  if (a->is_ptr || a->rec < 0)
    return;
  const struct lendle_record *rec = &F->tu->records[a->rec];
  if (!rec->has_def || rec->is_union)
    return;
  for (uint32_t k = 0, i = 0; k < rec->fields.n && i < inits.n; k++) {
    int32_t init = inits.v[i++];
    struct ann fa = type_ann(F, F->tu->fields[rec->fields.v[k]].type);
    lendle_loc l = nodes[init].loc ? nodes[init].loc : loc;
    if (nodes[init].kind == LENDLE_N_INITLIST)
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
  const struct lendle_node *nodes = F->nodes;
  for (uint32_t i = 0; i < fn->nnodes; i++) {
    const struct lendle_node *n = &nodes[i];
    // (only values that aren't plainly a raw lvalue's: those know it)
    if ((n->flags & LENDLE_F_PTR) && !(n->flags & LENDLE_F_NPC) &&
        (n->kind == LENDLE_N_ECAST || n->kind == LENDLE_N_BINARY || n->kind == LENDLE_N_COND) &&
        raw_source(F, (int32_t)i)) {
      if (!F->rawn)
        F->rawn = arena_zalloc(F->A, fn->nnodes + 1);
      F->rawn[i] = 1;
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
        int32_t v = n->list.v[k], init = n->list.v[k + 1];
        if (init < 0)
          continue;
        struct ann a = var_ann(F, v);
        lendle_loc l = nodes[init].loc ? nodes[init].loc : n->loc;
        if (nodes[init].kind == LENDLE_N_INITLIST)
          raw_init(F, &a, init, l, 0);
        else
          raw_convert(F, &a, init, l);
      }
      break;
    case LENDLE_N_COMPLIT:
      if (n->a >= 0 && nodes[n->a].kind == LENDLE_N_INITLIST) {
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
        raw_convert(F, &F->self->ret, n->a, nodes[n->a].loc ? nodes[n->a].loc : n->loc);
      break;
    case LENDLE_N_CALL: {
      const struct LT(sig, r) *sg = n->sig >= 0 ? &F->sigs[n->sig] : NULL;
      for (uint32_t k = 0; k < n->list.n / 2; k++) {
        int32_t arg = n->list.v[2 * k];
        lendle_loc l = (lendle_loc)n->list.v[2 * k + 1];
        struct ann pa = {0};
        pa.lt = LT_NONE;
        pa.rec = -1;
        if (sg && k < sg->np)
          pa = sg->params[k];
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
  const struct lendle_node *nodes = F->nodes;
  for (int d = 0; e >= 0 && d < 64; d++) {
    const struct lendle_node *n = &nodes[e];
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
  const struct lendle_record *rec = &F->tu->records[F->tu->fields[f].rec];
  return rec->slice_ptr == f ? 1 : rec->slice_len == f ? 2 : 0;
}

// This function is one of record rec's own (slice_impl).
lifetimes(r) static bool impl_of(const struct LT(fa, r) *F, lendle_id rec) {
  for (uint32_t i = 0; i < F->fn->impls.n; i++)
    if (F->fn->impls.v[i] == rec)
      return true;
  return false;
}

// "the length of slice type 'struct buf'", for messages.
lifetimes(r) static void slice_what(const struct LT(fa, r) *F, int32_t f, int which, char *buf,
                                    size_t n) {
  const char *name = F->tu->strs[F->tu->records[F->tu->fields[f].rec].name];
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
  if (slice_field(F, f) != 1 || impl_of(F, F->tu->fields[f].rec))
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
  const struct lendle_node *nodes = F->nodes;
  while (e >= 0 && (nodes[e].kind == LENDLE_N_FULL ||
                    (nodes[e].kind == LENDLE_N_ICAST && nodes[e].op == LENDLE_C_NOOP)))
    e = nodes[e].a;
  if (e < 0 || nodes[e].kind != LENDLE_N_ICAST || nodes[e].op != LENDLE_C_DECAY)
    return -1;
  int32_t arr = nodes[e].a;
  if (arr < 0 || nodes[arr].type < 0)
    return 0;
  return (int64_t)F->tu->types[nodes[arr].type].count;
}

// p[k] or p + k (node i; k a constant if LENDLE_F2_KONST, a counting
// loop's variable between ilo and ival if LENDLE_F2_LOOP) with pointer p:
// allowed into an array of N with 0 <= k < N, and for k == 0 (p[0] is *p).
// The diagnostic it needs (0: none); report: emit it.
lifetimes(r) static int bounds_access(struct LT(fa, r) *F, int32_t i, int32_t p, bool index,
                                      bool report) {
  const struct lendle_node *n = &F->nodes[i];
  if (raw_source(F, p))
    return 0; // (a raw pointer: dereferencing it needs unsafe already)
  int32_t f = field_read(F, p);
  if (slice_field(F, f) == 1 && !impl_of(F, F->tu->fields[f].rec)) {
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
    snprintf(what, sizeof what, "its loop takes the %s from %lld to %lld, and '%s' has %lld element%s",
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
  const struct lendle_node *nodes = F->nodes;
  for (int d = 0; e >= 0 && d < 64; d++) {
    const struct lendle_node *n = &nodes[e];
    if (n->kind == LENDLE_N_FULL || n->kind == LENDLE_N_ICAST ||
        (n->kind == LENDLE_N_ECAST && (n->op == LENDLE_C_NOOP || n->op == LENDLE_C_BITCAST))) {
      e = n->a;
      continue;
    }
    if (n->kind == LENDLE_N_BINARY && n->op == LENDLE_B_ADDITIVE && (n->flags & LENDLE_F_PTR) &&
        n->a >= 0 && n->b >= 0)
      return bounds_access(F, e, (nodes[n->a].flags & LENDLE_F_PTR) ? n->a : n->b, false,
                           false) != 0;
    if (((n->kind == LENDLE_N_UNARY && n->op == LENDLE_U_INCDEC) ||
         (n->kind == LENDLE_N_BINARY && n->op == LENDLE_B_COMPOUND)) && n->a >= 0 &&
        (nodes[n->a].flags & LENDLE_F_PTR))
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
  if (!which || impl_of(F, F->tu->fields[f].rec))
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
  const struct lendle_node *nodes = F->nodes;
  while (e >= 0 && (nodes[e].kind == LENDLE_N_ICAST || nodes[e].kind == LENDLE_N_FULL))
    e = nodes[e].a;
  if (e < 0)
    return true;
  const struct lendle_node *n = &nodes[e];
  return n->kind == LENDLE_N_IMPLICIT || (n->flags & LENDLE_F_NPC) ||
         ((n->flags & LENDLE_F_ICONST) && n->ival == 0);
}

// An initializer list for a value of this type (C order, as init_list
// reads it): giving a slice type's pointer or length a value is setting
// it (an empty slice, {0} or {NULL, 0}, is fine).
lifetimes(r) static void slice_init(struct LT(fa, r) *F, lendle_id type, int32_t il, lendle_loc loc,
                                    int depth) {
  const struct lendle_tu *tu = F->tu;
  const struct lendle_node *nodes = F->nodes;
  if (type < 0 || depth > 64)
    return;
  const struct lendle_type *t = &tu->types[type];
  struct lendle_list inits = nodes[il].list;
  if (t->is_array) {
    for (uint32_t i = 0; i < inits.n; i++)
      if (nodes[inits.v[i]].kind == LENDLE_N_INITLIST)
        slice_init(F, t->pointee, inits.v[i], loc, depth + 1);
    return;
  }
  if (t->is_ptr || t->rec < 0)
    return;
  const struct lendle_record *rec = &tu->records[t->rec];
  if (!rec->has_def || rec->is_union)
    return;
  for (uint32_t k = 0, i = 0; k < rec->fields.n && i < inits.n; k++) {
    int32_t init = inits.v[i++];
    lendle_id f = rec->fields.v[k];
    lendle_loc l = nodes[init].loc ? nodes[init].loc : loc;
    if (nodes[init].kind == LENDLE_N_INITLIST) {
      slice_init(F, tu->fields[f].type, init, l, depth + 1);
      continue;
    }
    int which = slice_field(F, f);
    if (!which || impl_of(F, t->rec) || zero_init(F, init))
      continue;
    char what[160];
    slice_what(F, f, which, what, sizeof what);
    diag_error(F->D, l, LENDLE_D_SliceField, 2, tu->strs[tu->fields[f].name], what);
  }
}

lifetimes(r) static void check_bounds(struct LT(fa, r) *F) {
  const struct lendle_fn *fn = F->fn;
  const struct lendle_node *nodes = F->nodes;
  if (!fn->bounds)
    return;
  // a slice type's own functions are trusted for indexing and arithmetic
  bool trusted = fn->impls.n > 0;
  for (uint32_t i = 0; i < fn->nnodes; i++) {
    const struct lendle_node *n = &nodes[i];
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
        if (!trusted && (nodes[n->a].flags & LENDLE_F_PTR) && !raw_lval(F, n->a))
          bounds_error(F, n->loc, LENDLE_D_BoundsArith, n->a, NULL);
      } else if (n->op == LENDLE_U_ADDR) {
        slice_field_write(F, n->a, n->loc, false);
      }
      break;
    case LENDLE_N_BINARY:
      if (n->a < 0 || n->b < 0)
        break;
      if (n->op == LENDLE_B_ADDITIVE && !trusted) {
        bool pa = (nodes[n->a].flags & LENDLE_F_PTR) != 0, pb = (nodes[n->b].flags & LENDLE_F_PTR) != 0;
        int32_t p = pa ? n->a : n->b;
        // p + k, k + p, p - k (p - q, two pointers, reads no memory)
        if ((n->flags & LENDLE_F_PTR) && !(pa && pb) && !reported_arith(F, p))
          bounds_access(F, (int32_t)i, p, false, true);
      } else if (n->op == LENDLE_B_ASSIGN || n->op == LENDLE_B_COMPOUND) {
        bool step = n->op == LENDLE_B_COMPOUND && (nodes[n->a].flags & LENDLE_F_PTR);
        if (slice_field_write(F, n->a, n->loc, step))
          break;
        if (step && !trusted && !raw_lval(F, n->a) &&
            !((n->flags2 & LENDLE_F2_KONST) && n->ival == 0))
          bounds_error(F, n->loc, LENDLE_D_BoundsArith, n->a, NULL);
      }
      break;
    case LENDLE_N_DECL:
      for (uint32_t k = 0; k + 1 < n->list.n; k += 2) {
        int32_t v = n->list.v[k], init = n->list.v[k + 1];
        if (init >= 0 && nodes[init].kind == LENDLE_N_INITLIST)
          slice_init(F, F->vars[v].type, init, nodes[init].loc ? nodes[init].loc : n->loc, 0);
      }
      break;
    case LENDLE_N_COMPLIT:
      if (n->a >= 0 && nodes[n->a].kind == LENDLE_N_INITLIST)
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
lifetimes(r) static void infer_readonly(struct LT(fa, r) *F, bool *inferred);

lifetimes(r) static void infer_vars(struct LT(fa, r) *F) {
  const struct lendle_fn *fn = F->fn;
  const struct lendle_var *vars = F->vars;
  const struct lendle_node *nodes = F->nodes;
  bool *owned = arena_zalloc(F->A, fn->nvars + 1);
  for (uint32_t i = 0; i < fn->nnodes; i++) {
    const struct lendle_node *n = &nodes[i];
    if (n->kind == LENDLE_N_DECL) {
      for (uint32_t k = 0; k + 1 < n->list.n; k += 2)
        if (owned_source(F, n->list.v[k + 1]))
          owned[n->list.v[k]] = true;
    } else if (n->kind == LENDLE_N_BINARY && n->op == LENDLE_B_ASSIGN &&
               nodes[n->a].kind == LENDLE_N_VAR && nodes[n->a].var >= 0) {
      if (owned_source(F, n->b))
        owned[nodes[n->a].var] = true;
    } else if (n->kind == LENDLE_N_CALL && n->sig >= 0) {
      // getline(&line, ...): line holds what the callee allocates
      const struct LT(sig, r) *sg = &F->sigs[n->sig];
      for (uint32_t k = 0; k < n->list.n / 2 && k < sg->np; k++) {
        if (!sg->params[k].is_ptr || sg->params[k].inner_kind != LENDLE_PK_OWN)
          continue;
        int32_t e = n->list.v[2 * k];
        while (e >= 0 && (nodes[e].kind == LENDLE_N_ICAST || nodes[e].kind == LENDLE_N_ECAST ||
                          nodes[e].kind == LENDLE_N_FULL))
          e = nodes[e].a;
        if (e >= 0 && nodes[e].kind == LENDLE_N_UNARY && nodes[e].op == LENDLE_U_ADDR &&
            nodes[nodes[e].a].kind == LENDLE_N_VAR && nodes[nodes[e].a].var >= 0)
          owned[nodes[nodes[e].a].var] = true;
      }
    }
  }
  bool *inferred = arena_zalloc(F->A, fn->nvars + 1);
  bool *dflt = arena_zalloc(F->A, fn->nvars + 1);
  for (uint32_t v = 0; v < fn->nvars; v++) {
    struct ann a = ann_of(F->T, vars[v].type);
    lendle_id pi = vars[v].param;
    if (pi >= 0 && (uint32_t)pi < F->self->np && vars[v].local) {
      // a parameter is what the function's contract says, defaults and
      // allocator attributes applied: the same object calls are checked
      // against (docs/core.md)
      a = F->self->params[pi];
    } else if (a.is_ptr && a.kind == LENDLE_PK_NONE && !a.fn_ptr && vars[v].local) {
      if (pi >= 0) {
      } else if (owned[v] && !a.is_array) {
        a.kind = LENDLE_PK_OWN;
      } else {
        a.kind = a.pointee_const ? LENDLE_PK_REF : LENDLE_PK_MUT;
        a.lt = F->T->s_under;
        inferred[v] = a.kind == LENDLE_PK_MUT;
        dflt[v] = !a.is_array;
      }
    }
    F->vann[v] = a;
  }
  // A local given a raw pointer is raw (Rust's `let p = n.prev;`), which
  // can make more locals raw: repeat until nothing changes.
  for (bool more = true; more;) {
    more = false;
    for (uint32_t i = 0; i < fn->nnodes; i++) {
      const struct lendle_node *n = &nodes[i];
      int32_t v = -1, src = -1;
      for (uint32_t k = 0; n->kind == LENDLE_N_DECL && k + 1 < n->list.n; k += 2) {
        int32_t w = n->list.v[k], init = n->list.v[k + 1];
        if (dflt[w] && F->vann[w].kind != LENDLE_PK_RAW && init >= 0 && raw_source(F, init)) {
          v = w;
          break;
        }
      }
      if (n->kind == LENDLE_N_BINARY && n->op == LENDLE_B_ASSIGN &&
          nodes[n->a].kind == LENDLE_N_VAR && nodes[n->a].var >= 0) {
        int32_t w = nodes[n->a].var;
        src = n->b;
        if (dflt[w] && F->vann[w].kind != LENDLE_PK_RAW && raw_source(F, src))
          v = w;
      }
      if (v < 0)
        continue;
      F->vann[v].kind = LENDLE_PK_RAW;
      F->vann[v].lt = LT_NONE;
      inferred[v] = false;
      more = true;
    }
  }
  // Mutable borrows given a shared one become shared; that can make more
  // locals shared, so repeat until nothing changes.
  bool changed = true;
  while (changed) {
    changed = false;
    for (uint32_t i = 0; i < fn->nnodes; i++) {
      const struct lendle_node *n = &nodes[i];
      if (n->kind == LENDLE_N_DECL) {
        for (uint32_t k = 0; k + 1 < n->list.n; k += 2) {
          int32_t v = n->list.v[k];
          if (inferred[v] && shared_source(F, n->list.v[k + 1])) {
            F->vann[v].kind = LENDLE_PK_REF;
            inferred[v] = false;
            changed = true;
          }
        }
      } else if (n->kind == LENDLE_N_BINARY && n->op == LENDLE_B_ASSIGN &&
                 nodes[n->a].kind == LENDLE_N_VAR && nodes[n->a].var >= 0) {
        int32_t v = nodes[n->a].var;
        if (inferred[v] && shared_source(F, n->b)) {
          F->vann[v].kind = LENDLE_PK_REF;
          inferred[v] = false;
          changed = true;
        }
      } else if (n->kind == LENDLE_N_CALL && n->sig >= 0 && n->list.n >= 4 &&
                 F->sigs[n->sig].builtin == B_STRTOL && shared_source(F, n->list.v[0])) {
        // strtol(s, &end, 10): end points into s
        int32_t e = n->list.v[2];
        while (e >= 0 && (nodes[e].kind == LENDLE_N_ICAST || nodes[e].kind == LENDLE_N_ECAST))
          e = nodes[e].a;
        if (e >= 0 && nodes[e].kind == LENDLE_N_UNARY && nodes[e].op == LENDLE_U_ADDR &&
            nodes[nodes[e].a].kind == LENDLE_N_VAR) {
          int32_t v = nodes[nodes[e].a].var;
          if (v >= 0 && inferred[v]) {
            F->vann[v].kind = LENDLE_PK_REF;
            inferred[v] = false;
            changed = true;
          }
        }
      }
    }
  }
  infer_readonly(F, inferred);
}

// Every variable read in the expression tree of e (calls excluded: their
// arguments are uses of their own) is marked in mu.
lifetimes(r) static bool mark_vars(const struct LT(fa, r) *F, int32_t e, bool *mu) {
  bool news = false;
  if (e < 0)
    return news;
  struct LT(ivec, r) stk = {NULL, 0, 0};
  ivec_push(F->A, &stk, e);
  while (stk.n) {
    int32_t x = stk.v[--stk.n];
    const struct lendle_node *n = &F->nodes[x];
    if (n->kind == LENDLE_N_VAR && n->var >= 0 && !mu[n->var]) {
      mu[n->var] = true;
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
lifetimes(r) static void infer_readonly(struct LT(fa, r) *F, bool *inferred) {
  const struct lendle_fn *fn = F->fn;
  const struct lendle_node *nodes = F->nodes;
  uint32_t nv = fn->nvars;
  bool any = false;
  for (uint32_t v = 0; v < nv; v++)
    any |= inferred[v];
  if (!any)
    return;
  bool *mu = arena_zalloc(F->A, nv + 1);
  // &p given to a parameter `T *ref(a) *` (an out-parameter that hands
  // back a shared borrow): the callee may store a shared borrow in p and
  // read through it, never write through it, so p may stay shared. naddr
  // counts each variable's &v, nshared those of this kind.
  bool *shared_addr = arena_zalloc(F->A, fn->nnodes + 1);
  uint32_t *naddr = arena_zalloc(F->A, (nv + 1) * sizeof(uint32_t));
  uint32_t *nshared = arena_zalloc(F->A, (nv + 1) * sizeof(uint32_t));
  for (uint32_t i = 0; i < fn->nnodes; i++) {
    const struct lendle_node *n = &nodes[i];
    if (n->kind == LENDLE_N_UNARY && n->op == LENDLE_U_ADDR && nodes[n->a].kind == LENDLE_N_VAR &&
        nodes[n->a].var >= 0)
      naddr[nodes[n->a].var]++;
    if (n->kind != LENDLE_N_CALL || n->sig < 0)
      continue;
    const struct LT(sig, r) *sg = &F->sigs[n->sig];
    for (uint32_t k = 0; 2 * k < n->list.n && k < sg->np; k++) {
      int32_t e = n->list.v[2 * k];
      const struct ann *pa = &sg->params[k];
      if (e < 0 || !pa->is_ptr || pa->fn_ptr || pa->inner_kind != LENDLE_PK_REF)
        continue;
      const struct lendle_node *x = &nodes[e];
      if (x->kind == LENDLE_N_UNARY && x->op == LENDLE_U_ADDR && nodes[x->a].kind == LENDLE_N_VAR &&
          nodes[x->a].var >= 0 && !shared_addr[e]) {
        shared_addr[e] = true;
        nshared[nodes[x->a].var]++;
      }
    }
  }
  // copies: src[i] flows into dst[i]'s variable (a local pointer)
  struct LT(ivec, r) cdst = {NULL, 0, 0}, csrc = {NULL, 0, 0};
  for (uint32_t i = 0; i < fn->nnodes; i++) {
    const struct lendle_node *n = &nodes[i];
    switch (n->kind) {
    case LENDLE_N_DECL:
      for (uint32_t k = 0; k + 1 < n->list.n; k += 2) {
        int32_t v = n->list.v[k], e = n->list.v[k + 1];
        if (v < 0 || e < 0)
          continue;
        if (F->vann[v].is_ptr && !F->vann[v].is_array) {
          ivec_push(F->A, &cdst, v);
          ivec_push(F->A, &csrc, e);
        }
      }
      break;
    case LENDLE_N_BINARY:
      if (n->op != LENDLE_B_ASSIGN && n->op != LENDLE_B_COMPOUND)
        break;
      if (n->op == LENDLE_B_ASSIGN && nodes[n->a].kind == LENDLE_N_VAR && nodes[n->a].var >= 0 &&
          F->vars[nodes[n->a].var].local) {
        int32_t w = nodes[n->a].var;
        if (F->vann[w].is_ptr && !F->vann[w].is_array) {
          ivec_push(F->A, &cdst, w);
          ivec_push(F->A, &csrc, n->b);
        }
        break;
      }
      if (nodes[n->a].kind == LENDLE_N_VAR)
        break; // p += n, or an integer
      mark_vars(F, n->a, mu); // a write through what the left side reaches
      mark_vars(F, n->b, mu); // a pointer stored in memory
      break;
    case LENDLE_N_UNARY:
      if (n->op == LENDLE_U_INCDEC && nodes[n->a].kind != LENDLE_N_VAR)
        mark_vars(F, n->a, mu);
      else if (n->op == LENDLE_U_ADDR && nodes[n->a].kind == LENDLE_N_VAR && !shared_addr[i])
        mark_vars(F, n->a, mu); // &p (unless given to a T *ref(a) * parameter: above)
      break;
    case LENDLE_N_CALL: {
      const struct LT(sig, r) *sg = n->sig >= 0 ? &F->sigs[n->sig] : NULL;
      for (uint32_t k = 0; 2 * k < n->list.n; k++) {
        int32_t e = n->list.v[2 * k];
        if (e < 0)
          continue;
        const struct ann *pa = sg && k < sg->np ? &sg->params[k] : NULL;
        if (pa && !pa->is_ptr && !pa->fn_ptr)
          continue;
        if (pa && pa->is_ptr && !pa->fn_ptr &&
            (pa->kind == LENDLE_PK_REF || (pa->kind == LENDLE_PK_NONE && pa->pointee_const)))
          continue;
        if (shared_addr[e])
          continue;
        // a value with no pointer in it (printf("%c", *p)) lends nothing
        lendle_id ty = nodes[e].type;
        if (!pa && ty >= 0 && !F->tu->types[ty].is_ptr && !F->tu->types[ty].is_array &&
            F->tu->types[ty].rec < 0)
          continue;
        mark_vars(F, e, mu);
      }
      break;
    }
    case LENDLE_N_RETURN:
      if (n->a >= 0 && !(F->self->ret.is_ptr && F->self->ret.kind == LENDLE_PK_REF))
        mark_vars(F, n->a, mu);
      break;
    case LENDLE_N_INITLIST:
    case LENDLE_N_COMPLIT:
    case LENDLE_N_OTHER:
      mark_vars(F, (int32_t)i, mu);
      break;
    default:
      break;
    }
  }
  // a copy into a local that isn't an inferred one: one that may be
  // written through (a mutable or owned local, a parameter) makes the
  // source mutable; then follow copies into used locals to a fixpoint
  for (uint32_t c = 0; c < cdst.n; c++) {
    int32_t w = cdst.v[c];
    if (!inferred[w] && !(F->vann[w].is_ptr && F->vann[w].kind == LENDLE_PK_REF))
      mark_vars(F, csrc.v[c], mu);
  }
  bool changed = true;
  while (changed) {
    changed = false;
    for (uint32_t c = 0; c < cdst.n; c++) {
      int32_t w = cdst.v[c];
      if (!inferred[w] || !mu[w])
        continue;
      if (mark_vars(F, csrc.v[c], mu))
        changed = true;
    }
  }
  for (uint32_t v = 0; v < nv; v++)
    if (inferred[v] && !mu[v] && (!F->vars[v].addr_taken || (naddr[v] > 0 && naddr[v] == nshared[v]))) {
      F->vann[v].kind = LENDLE_PK_REF;
      inferred[v] = false;
    }
}

// call_parent/call_arg: for each call, the call whose argument it is part of
// (the innermost), as f(g(x), h(y)) makes h's call inside f's argument 1.
lifetimes(r) static void compute_call_parents(struct LT(fa, r) *F) {
  const struct lendle_fn *fn = F->fn;
  const struct lendle_node *nodes = F->nodes;
  F->call_parent = arena_alloc(F->A, (fn->nnodes + 1) * sizeof(int32_t));
  memset(F->call_parent, 0xff, (fn->nnodes + 1) * sizeof(int32_t));
  F->call_arg = arena_zalloc(F->A, (fn->nnodes + 1) * sizeof(uint32_t));
  struct LT(ivec, r) stk = {NULL, 0, 0};
  for (uint32_t c = 0; c < fn->nnodes; c++) {
    if (nodes[c].kind != LENDLE_N_CALL)
      continue;
    for (uint32_t k = 0; 2 * k < nodes[c].list.n; k++) {
      stk.n = 0;
      if (nodes[c].list.v[2 * k] >= 0)
        ivec_push(F->A, &stk, nodes[c].list.v[2 * k]);
      while (stk.n) {
        int32_t x = stk.v[--stk.n];
        if (nodes[x].kind == LENDLE_N_CALL) {
          F->call_parent[x] = (int32_t)c;
          F->call_arg[x] = k;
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
  const struct lendle_node *nodes = F->nodes;
  while (e >= 0 && (nodes[e].kind == LENDLE_N_FULL ||
                    (nodes[e].kind == LENDLE_N_ICAST && nodes[e].op != LENDLE_C_LTOR)))
    e = nodes[e].a;
  return e >= 0 && nodes[e].kind == LENDLE_N_CALL ? e : -1;
}
lifetimes(r) static void compute_res_dest(struct LT(fa, r) *F) {
  const struct lendle_fn *fn = F->fn;
  const struct lendle_node *nodes = F->nodes;
  F->res_dest = arena_zalloc(F->A, fn->nnodes + 1);
  for (uint32_t i = 0; i < fn->nnodes; i++) {
    const struct lendle_node *n = &nodes[i];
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
        int32_t d = strip_value(F, n->list.v[j + 1]);
        if (d >= 0)
          F->res_dest[d] = RD_DECL;
      }
    }
    if (c >= 0)
      F->res_dest[c] = k;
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
  F.sigs = T->sigs;
  F.self = &T->sigs[fn->sig];
  F.D = D;
  F.cur_block = -1;
  F.def_cur = -1;
  F.vann = arena_alloc(A, (fn->nvars + 1) * sizeof(struct ann));
  infer_vars(&F);
  check_raw(&F);
  check_bounds(&F);
  // a pointer variable whose type lendle can't read (fail closed)
  for (uint32_t v = 0; v < fn->nvars; v++) {
    lendle_id t = fn->vars[v].type;
    if (t >= 0 && T->tu->types[t].unknown)
      diag_error(F.D, fn->vars[v].loc, LENDLE_D_UntrackedType, 2, T->tu->strs[fn->vars[v].name],
                 "a spelling it doesn't know");
    if (t >= 0 && T->tu->types[t].raw_mixed && fn->vars[v].param < 0)
      diag_error(F.D, fn->vars[v].loc, LENDLE_D_RawMixed, 2, T->tu->strs[fn->vars[v].name],
                 "another annotation");
  }

  // root places: one per variable, with the variable's id
  F.cplaces = fn->nvars + 64;
  F.places = arena_alloc(A, F.cplaces * sizeof(struct place));
  for (uint32_t v = 0; v < fn->nvars; v++) {
    struct place p = {-1, (int32_t)v, -1, fn->vars[v].type, -1, 0, PK_ROOT, false, false, false,
                      false, false, PK_ROOT, false};
    F.places[v] = p;
  }
  F.nplaces = fn->nvars;
  F.region_of = arena_alloc(A, (fn->nnodes + 1) * sizeof(int32_t));
  memset(F.region_of, 0xff, (fn->nnodes + 1) * sizeof(int32_t));
  F.vals = arena_alloc(A, (fn->nnodes + 1) * sizeof(struct LT(absval, r)));
  F.has_val = arena_zalloc(A, fn->nnodes + 1);
  F.deref_loans = arena_zalloc(A, fn->nvars + 1);
  F.holders = arena_zalloc(A, (fn->nvars + 1) * sizeof(struct LT(ivec, r)));
  F.holders_all = arena_zalloc(A, fn->nvars + 1);
  F.rec_owns = arena_zalloc(A, T->tu->nrecords + 1);
  F.rec_region = arena_zalloc(A, T->tu->nrecords + 1);
  F.rec_stamp = arena_zalloc(A, (T->tu->nrecords + 1) * sizeof(uint32_t));
  for (uint32_t i = 0; i < F.self->np; i++)
    if (ann_borrow(&F.self->params[i]) && F.self->plt[i] != T->s_static &&
        F.self->plt[i] != T->s_region && reaches_region(&F, &F.self->params[i]))
      ivec_push(A, &F.r_out, F.self->plt[i]);
  F.nwords = (fn->nvars + 63) / 64 + 1;
  F.cur = arena_zalloc(A, F.nwords * sizeof(uint64_t));
  F.block_stamp = arena_zalloc(A, (fn->nblocks + 1) * sizeof(uint32_t));
  F.var_stamp = arena_zalloc(A, (fn->nvars + 1) * sizeof(uint32_t));
  F.site_of = arena_zalloc(A, fn->nnodes + 1);
  F.stvar = arena_zalloc(A, fn->nvars + 1);
  F.repointed = arena_zalloc(A, fn->nvars + 1);
  F.flag_rel = arena_zalloc(A, fn->nvars + 1);
  F.flag_k = arena_zalloc(A, (fn->nvars + 1) * sizeof(int64_t));
  F.flag_node = arena_zalloc(A, fn->nnodes + 1);
  F.site_node = arena_zalloc(A, 256 * sizeof(int32_t));
  if (F.self->status) {
    F.self_site = ++F.nsites;
    F.site_node[F.self_site] = -1;
  }
  F.ret_out = arena_zalloc(A, (fn->nblocks + 1) * sizeof(int32_t));
  F.escaped = arena_zalloc(A, fn->nvars + 1);
  F.wr_rec = arena_zalloc(A, (T->tu->nrecords + 1) * sizeof(uint32_t));
  F.wr_slot = arena_zalloc(A, (T->tu->nrecords + 1) * sizeof(uint32_t));
  F.wr_seen = arena_zalloc(A, (2 * T->tu->ntypes + 1) * sizeof(uint32_t));

  find_status_vars(&F);
  find_repointed(&F);
  find_array_ptrs(&F);
  find_escaped(&F);
  double t0 = prof_now();
  compute_use_def(&F);
  compute_call_parents(&F);
  compute_res_dest(&F);
  for (uint32_t i = 0; i < F.self->np && i < fn->params.n; i++)
    if (F.self->retout[i])
      ivec_push(A, &F.retout, fn->params.v[i]);
  compute_rpo(&F);
  compute_liveness(&F);
  if (T->profile)
    prof_add(P_LIVE, prof_now() - t0);
  dataflow(&F);
  arena_release(A, mark);
}
