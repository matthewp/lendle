// bcir.h: the IR between bc-check's clang frontend (C++) and its checker
// core (C). Plain C structs, built by tool/Lower.cpp and read by core/*.c.
//
// One translation unit is a set of tables (types, records, fields,
// signatures, locations) plus the declarations to check and the function
// bodies to analyse. A function body is a CFG whose blocks hold elements in
// evaluation order; each element evaluates one node. Nodes mirror the C
// expressions the checker cares about (variable, member, deref, cast,
// call, assignment, ...), so the core can decide what a read means (a move,
// a borrow, a copy) from the destination's annotations, the way the
// original C++ checker did on the clang AST.
//
// Everything here is immutable and outlives the core's run, hence
// ref(static) throughout. Strings, types, records, fields, signatures and
// locations are referred to by index. Location 0 is "no location"; the
// frontend maps the others back to clang SourceLocations.
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "borrow.h"
#ifdef __BORROWCK__
#pragma bc checked
#endif

#ifdef __cplusplus
extern "C" {
#endif

typedef int32_t bc_id;  // index into a table, -1 for none
typedef uint32_t bc_loc; // location id, 0 for none

// Pointer kind of one pointer level.
enum bc_pk { BC_PK_NONE, BC_PK_OWN, BC_PK_REF, BC_PK_MUT };

// A list of indices (string ids, type ids, node ids, ...).
struct bc_list {
  const bc_id *ref(static) v;
  uint32_t n;
};

// What the annotations say about one (sugared) type.
struct bc_type {
  bool is_ptr;        // outermost level (after arrays) is a pointer
  bool is_array;      // an array of the thing described
  bool fn_ptr;        // pointer to function
  bool pointee_const; // const pointee
  uint8_t kind;       // enum bc_pk of the outermost pointer
  uint8_t inner_kind; // second level (T *own *own)
  bc_id lt;           // its lifetime name (string), -1 if none
  struct bc_list args; // struct lifetime arguments (strings)
  bc_id rec;          // the struct (value or pointee), -1 if none
  bc_id pointee;      // the type one pointer/array level down, -1 if none
};

struct bc_record {
  bc_id name;
  struct bc_list fields; // field ids, in order
  struct bc_list lts;    // declared lifetimes (strings)
  bool has_def;
  bool is_union;
};

struct bc_field {
  bc_id name;
  bc_id type;
  bc_id rec;
  bc_loc loc;
};

// A callee as declared: the redeclaration whose annotations count.
struct bc_sig {
  bc_id name;
  struct bc_list params; // parameter types
  bc_id ret;             // return type
  bool annotated;        // some parameter or the result has an annotation
  bool variadic;
  bool mark;    // region_mark
  bool release; // region_release
};

struct bc_param {
  bc_id name;
  bc_id type;
  bc_loc loc;
};

// Declarations in the order the frontend met them, for the declaration
// checks (missing annotations, undeclared lifetimes, failed elision).
enum bc_decl_kind { BC_DECL_FUNC, BC_DECL_RECORD, BC_DECL_GLOBAL };

struct bc_decl {
  uint8_t kind;
  bc_id name;
  bc_loc loc;
  bc_id type;    // FUNC: return type; GLOBAL: its type
  bc_id sig;     // FUNC: signature built from this declaration
  bc_id rec;     // RECORD
  bool is_main;  // FUNC
  struct bc_list lts; // FUNC: declared lifetimes
  const struct bc_param *ref(static) params; // FUNC
  uint32_t nparams;
};

struct bc_var {
  bc_id name;
  bc_id type;
  bc_loc loc;
  bc_id param; // parameter index, -1 if not a parameter
  bool local;  // local storage (params and automatic variables)
};

enum bc_node_kind {
  BC_N_OTHER,     // anything the checker doesn't look into
  BC_N_VAR,       // var
  BC_N_MEMBER,    // a.field / a->field (op = 1 for ->); field -1 if not a plain field
  BC_N_UNARY,     // op: enum bc_unop, a
  BC_N_INDEX,     // a[...], a = the base
  BC_N_ICAST,     // implicit cast, op: enum bc_cast, a
  BC_N_ECAST,     // explicit cast, op: enum bc_cast, a
  BC_N_BINARY,    // op: enum bc_binop, a, b
  BC_N_COND,      // a ? : b (a = true value, b = false value)
  BC_N_CALL,      // sig (-1: not a direct call), list = arguments
  BC_N_STRING,    // string literal
  BC_N_INITLIST,  // list = initializers
  BC_N_COMPLIT,   // compound literal, a = initializer
  BC_N_SCALAR,    // number / character literal, sizeof
  BC_N_IMPLICIT,  // implicit value initialization (zero)
  BC_N_FULL,      // wrapper with no effect of its own, a
  BC_N_DECL,      // declaration statement: list = (var, init node or -1)...;
                  // var = the declared variable if there is just one
  BC_N_RETURN,    // return statement, a = value or -1
};

enum bc_unop { BC_U_OTHER, BC_U_ADDR, BC_U_DEREF, BC_U_INCDEC };
enum bc_binop { BC_B_OTHER, BC_B_ASSIGN, BC_B_COMPOUND, BC_B_COMMA, BC_B_ADDITIVE, BC_B_EQ, BC_B_NE };
enum bc_cast {
  BC_C_OTHER, BC_C_LTOR, BC_C_DECAY, BC_C_NULL, BC_C_FUNC, BC_C_NOOP,
  BC_C_LBITCAST, BC_C_BITCAST, BC_C_PTRTOINT, BC_C_PTRTOBOOL,
};

enum bc_node_flag {
  BC_F_NPC = 1,        // a null pointer constant
  BC_F_INT = 2,        // integer type
  BC_F_PTR = 4,        // pointer type
  BC_F_ASSIGN_LHS = 8, // VAR: the left side of a plain assignment
  BC_F_DEREF_BASE = 16, // only used as the base of *p, p->f or p[i]
  BC_F_DISCARDED = 32, // CALL: the result is thrown away
};

struct bc_node {
  uint8_t kind;  // enum bc_node_kind
  uint8_t op;
  uint8_t flags; // enum bc_node_flag
  bc_id type;    // -1 for statements
  bc_loc loc;    // where it begins
  bc_id a, b;
  bc_id var;
  bc_id field;
  bc_id sig;
  bc_id free_sig; // ICAST LTOR: signature of the call it is an argument of
  struct bc_list list;
};

enum bc_elem_kind { BC_E_STMT, BC_E_END };

// BC_E_STMT evaluates node. BC_E_END ends var's storage at loc
// (triggered = it ends because a statement or scope ends).
struct bc_elem {
  uint8_t kind;
  bool triggered;
  bc_id node;
  bc_id var;
  bc_loc loc;
};

struct bc_block {
  const struct bc_elem *ref(static) elems;
  uint32_t nelems;
  struct bc_list succs; // block ids, -1 for an unreachable edge
  struct bc_list preds; // block ids, -1 for an unreachable edge
  bc_loc first_loc;     // first statement in the block, 0 if none
  bc_loc term_loc;      // its terminator statement, 0 if none
  bool no_return;
  // The branch condition tests a pointer against null:
  // null_node is the pointer, null when the condition is null_when_true.
  bc_id null_node;
  bool null_when_true;
};

struct bc_fn {
  bc_id name;
  bc_id sig;
  bc_loc rbrace;
  struct bc_list params; // var ids
  const struct bc_var *ref(static) vars; // in a fixed order (see Lower.cpp)
  uint32_t nvars;
  const struct bc_node *ref(static) nodes;
  uint32_t nnodes;
  const struct bc_block *ref(static) blocks;
  uint32_t nblocks;
  bc_id entry, exit;
};

struct bc_tu {
  const char *ref(static) const *ref(static) strs;
  uint32_t nstrs;
  const struct bc_type *ref(static) types;
  uint32_t ntypes;
  const struct bc_record *ref(static) records;
  uint32_t nrecords;
  const struct bc_field *ref(static) fields;
  uint32_t nfields;
  const struct bc_sig *ref(static) sigs;
  uint32_t nsigs;
  const struct bc_decl *ref(static) decls;
  uint32_t ndecls;
  const struct bc_fn *ref(static) fns;
  uint32_t nfns;
  const bool *ref(static) loc_unchecked; // by location id: inside unchecked { }
  uint32_t nlocs;
};

// Diagnostics, in the order the core reports them.
enum bc_diag_kind {
  // ownership
  BC_D_UseMoved, BC_D_UseFreed, BC_D_UseUninit, BC_D_DoubleFree, BC_D_Leak, BC_D_LeakMaybe,
  BC_D_LeakParam, BC_D_Overwrite, BC_D_FreeLeaksField, BC_D_MovePartial,
  BC_D_MoveOutOfRef, BC_D_MovedOutOfBorrow, BC_D_OwnFromBorrow, BC_D_OwnFromRaw,
  BC_D_OwnTempDiscarded, BC_D_OwnTempBorrowed,
  // borrows
  BC_D_UseWhileMut, BC_D_AssignBorrowed, BC_D_MoveBorrowed, BC_D_FreeBorrowed,
  BC_D_SharedWhileMut, BC_D_MutWhileShared, BC_D_MutTwice, BC_D_NotLongEnough,
  BC_D_ArgMutTwice, BC_D_ArgMutShared, BC_D_MutFromRef, BC_D_AssignThroughRef,
  BC_D_ReturnLocal, BC_D_ReturnOwnedLocal, BC_D_ReturnLtMismatch, BC_D_ReturnRegion,
  BC_D_StoreLocal, BC_D_StoreOwnedLocal, BC_D_StoreLtMismatch, BC_D_StoreRegion,
  // regions
  BC_D_RegionReleased, BC_D_RegionUnknown, BC_D_RegionAlreadyReleased,
  BC_D_RegionMismatch, BC_D_RegionOpenAtReturn,
  // declarations
  BC_D_NeedAnn, BC_D_NeedAnnRet, BC_D_NeedAnnLocal, BC_D_UndeclaredLt, BC_D_ElideFail,
  // notes
  BC_N_MovedHere, BC_N_FreedHere, BC_N_BorrowHere, BC_N_UsedLater, BC_N_DeclaredHere,
  BC_N_AllocHere, BC_N_RegionOpened, BC_N_Info,
  BC_D_Count
};

// Where diagnostics go: emit(ctx, kind, loc, nargs, arg0, arg1). The
// strings only live for the duration of the call.
typedef void (*bc_emit_fn)(void *ctx, int kind, bc_loc loc, int nargs,
                           const char *a0, const char *a1);

struct bc_options {
  bc_emit_fn emit;
  void *ref(static) ctx;
  bool debug;   // dump per-block states to stderr
  bool profile; // print where the time went to stderr
};

// Check a translation unit. Returns the number of errors reported.
int bc_check(const struct bc_tu *ref(_) tu, const struct bc_options *ref(_) opts);

// Print the IR (bc-check --dump-ir).
void bc_dump_ir(const struct bc_tu *ref(_) tu);

#ifdef __cplusplus
}
#endif
