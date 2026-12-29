// lendle_ir.h: the IR between lendle's clang frontend (C++) and its checker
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
// frontend maps the others back to clang SourceLocations. Every table is a
// slice type, its elements and how many there are, as the core checks
// itself with bounds on (core/slices.h has their getters).
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "lendle.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef int32_t lendle_id;  // index into a table, -1 for none
typedef uint32_t lendle_loc; // location id, 0 for none

// Pointer kind of one pointer level.
// LENDLE_PK_RAW: a raw pointer (`T *raw p`): no ownership, no loan; only
// unsafe code may dereference it or make a borrow or an owner of it.
enum lendle_pk { LENDLE_PK_NONE, LENDLE_PK_OWN, LENDLE_PK_REF, LENDLE_PK_MUT, LENDLE_PK_RAW };

// Status-correlated effects: a relation between a value and a constant
// (`ret == K`, the true edge of `if (rc != 0)`, ...).
enum lendle_rel { LENDLE_REL_NONE, LENDLE_REL_EQ, LENDLE_REL_NE, LENDLE_REL_LT, LENDLE_REL_LE,
                  LENDLE_REL_GT, LENDLE_REL_GE };
// When a parameter's effect happens (on_ok / on_err).
enum lendle_when { LENDLE_WHEN_ALWAYS, LENDLE_WHEN_OK, LENDLE_WHEN_ERR };
// Allocator wrappers (alloc_like, ...).
enum lendle_alloc { LENDLE_ALLOC_NONE, LENDLE_ALLOC_ALLOC, LENDLE_ALLOC_ZALLOC,
                    LENDLE_ALLOC_REALLOC, LENDLE_ALLOC_DEALLOC };

// A list of indices (string ids, type ids, node ids, ...).
struct lendle_list {
  const lendle_id *ref(static) v;
  uint32_t n;
} slice(v, n);

// Bytes and 64-bit integers (per location, per successor).
struct lendle_bytes {
  const uint8_t *ref(static) v;
  uint32_t n;
} slice(v, n);
struct lendle_i64s {
  const int64_t *ref(static) v;
  uint32_t n;
} slice(v, n);

// What the annotations say about one (sugared) type.
struct lendle_type {
  bool is_ptr;        // outermost level (after arrays) is a pointer
  bool is_array;      // an array of the thing described
  bool fn_ptr;        // pointer to function
  bool pointee_const; // const pointee
  bool is_void;       // void itself (what a void * points to)
  bool handle;        // ...spelled as a typedef name (typedef void CURL): a library's handle
  bool unknown;       // a pointer spelled in a way lendle can't read (an error where declared)
  bool raw_mixed;     // raw with another kind, an effect or a lifetime (an error where declared)
  bool is_uninit;     // uninit pointer: the owned fields it reaches aren't set yet
  bool is_drop;       // drop pointer: the callee releases the owned fields it reaches
  bool is_clear;      // clear pointer: ...and leaves them null (the struct stays usable)
  uint8_t when;       // enum lendle_when: on_ok / on_err
  uint8_t kind;       // enum lendle_pk of the outermost pointer
  uint8_t inner_kind; // second level (T *own *own)
  lendle_id lt;           // its lifetime name (string), -1 if none
  // ref(x, return) on the pointer an out-parameter points to: the
  // lifetime it leaves with (lt is the one it comes in with), -1 if none
  lendle_id lt2;
  struct lendle_list args; // struct lifetime arguments (strings)
  lendle_id rec;          // the struct (value or pointee), -1 if none
  lendle_id pointee;      // the type one pointer/array level down, -1 if none
  uint32_t count;         // an array of a constant size: its size (else 0)
};

// What a slice(ptr, len) annotation on a struct says is wrong with it.
enum lendle_slice_err {
  LENDLE_SLICE_OK,
  LENDLE_SLICE_ARGS,    // not two field names
  LENDLE_SLICE_NOFIELD, // slice_bad names no field of the struct
  LENDLE_SLICE_NOTPTR,  // the first isn't a data pointer or array field
  LENDLE_SLICE_NOTINT,  // the second isn't an integer field
};

struct lendle_types {
  const struct lendle_type *ref(static) v;
  uint32_t n;
} slice(v, n);

struct lendle_record {
  lendle_id name;
  struct lendle_list fields; // field ids, in order
  struct lendle_list lts;    // declared lifetimes (strings)
  bool has_def;
  bool is_union;
  // a slice type (struct buf { char *ptr; size_t len; } slice(ptr, len)):
  // its pointer and length fields, -1 if it isn't one
  lendle_id slice_ptr, slice_len;
  uint8_t slice_err;  // enum lendle_slice_err: the annotation is wrong
  lendle_id slice_bad; // LENDLE_SLICE_NOFIELD: the name (a string)
};

struct lendle_records {
  const struct lendle_record *ref(static) v;
  uint32_t n;
} slice(v, n);

struct lendle_field {
  lendle_id name;
  lendle_id type;
  lendle_id rec;
  lendle_loc loc;
};

struct lendle_fields {
  const struct lendle_field *ref(static) v;
  uint32_t n;
} slice(v, n);

struct lendle_lists {
  const struct lendle_list *ref(static) v;
  uint32_t n;
} slice(v, n);

// A callee as declared: the redeclaration whose annotations count.
enum lendle_format { LENDLE_FMT_NONE, LENDLE_FMT_PRINTF, LENDLE_FMT_SCANF };

struct lendle_sig {
  lendle_id name;
  struct lendle_list params; // parameter types
  lendle_id ret;             // return type
  bool annotated;        // some parameter or the result has an annotation
  bool variadic;
  // a format attribute (enum lendle_format): what it does with the
  // arguments in its `...` (printf reads them; scanf writes through them)
  uint8_t format;
  bool mark;    // region_mark
  bool release; // region_release
  // its body (or a function it calls, in this translation unit) stores into
  // a ref(region) global: memory of the caller's current region (h56)
  bool region_global;
  // Where the declaration comes from, which decides how unannotated
  // pointers in it are read (see README, "Defaults"):
  bool system;      // a system header: trusted, libc builtins apply
  bool system_first; // first declared in a system header (a libc function
                     // the user may have redeclared with annotations)
  bool unsafe_file; // a file marked #pragma lendle unsafe(file): trusted
  bool unsafe_fn;   // marked unsafe: trusted, body not checked
  // the name is a C library function's (tool/LibcNames.inc, or reserved:
  // it starts with '_'), whose unannotated pointer parameters are only
  // borrowed unless core/check.c's table says it keeps one
  bool libc;
  // declared under #pragma lendle borrows: its unannotated pointer
  // parameters and `...` are only borrowed for the call
  bool lends;
  bool is_main;     // main: its parameters stay unannotated
  // ok_if(K) / ok_unless(K): the call succeeds when its result is EQ / NE
  // ok_k (a bool result's are normalized to NE/EQ 0); REL_NONE if unsaid
  uint8_t ok_rel;
  uint8_t alloc;    // enum lendle_alloc
  int64_t ok_k;
  // Lifetimes named after a parameter (ref(bk)): by slot (each parameter,
  // then the result at index params.n), the parameter names of the
  // declaration that slot's annotations come from, -1 for a name that is
  // also a declared lifetime (lifetimes(...) wins). Empty: none known (a
  // function pointer type).
  struct lendle_lists pnames;
};

struct lendle_sigs {
  const struct lendle_sig *ref(static) v;
  uint32_t n;
} slice(v, n);

struct lendle_param {
  lendle_id name;
  lendle_id type;
  lendle_loc loc;
};

struct lendle_params {
  const struct lendle_param *ref(static) v;
  uint32_t n;
} slice(v, n);

// Declarations in the order the frontend met them, for the declaration
// checks (missing annotations, undeclared lifetimes, failed elision).
enum lendle_decl_kind { LENDLE_DECL_FUNC, LENDLE_DECL_RECORD, LENDLE_DECL_GLOBAL };

struct lendle_decl {
  uint8_t kind;
  lendle_id name;
  lendle_loc loc;
  lendle_id type;    // FUNC: return type; GLOBAL: its type
  lendle_id sig;     // FUNC: signature built from this declaration
  lendle_id rec;     // RECORD
  bool is_main;  // FUNC
  lendle_loc sig_loc; // FUNC: the annotated definition in another file
                      // whose signature calls use (0 if this one or none)
  bool attr_mismatch; // FUNC: its ok_if/ok_unless or allocator attribute
                      // isn't the contract's (an earlier declaration's)
  uint8_t bad_ann_arg; // FUNC: 1 / 2 if its ok_if / ok_unless argument can't be evaluated
  struct lendle_list lts; // FUNC: declared lifetimes
  struct lendle_params params; // FUNC
  // FUNC: a slice_impl(...) argument that names no struct (1) or a struct
  // that isn't a slice type (2); slice_impl_bad is that argument (a string)
  uint8_t slice_impl_err;
  lendle_id slice_impl_bad;
};

struct lendle_decls {
  const struct lendle_decl *ref(static) v;
  uint32_t n;
} slice(v, n);

struct lendle_var {
  lendle_id name;
  lendle_id type;
  lendle_loc loc;
  lendle_id param; // parameter index, -1 if not a parameter
  bool local;  // local storage (params and automatic variables)
  bool addr_taken; // &v appears somewhere (its value may change behind its back)
};

struct lendle_vars {
  const struct lendle_var *ref(static) v;
  uint32_t n;
} slice(v, n);

enum lendle_node_kind {
  LENDLE_N_OTHER,     // anything the checker doesn't look into
  LENDLE_N_VAR,       // var
  LENDLE_N_MEMBER,    // a.field / a->field (op = 1 for ->); field -1 if not a plain field
  LENDLE_N_UNARY,     // op: enum lendle_unop, a
  LENDLE_N_INDEX,     // a[...], a = the base
  LENDLE_N_ICAST,     // implicit cast, op: enum lendle_cast, a
  LENDLE_N_ECAST,     // explicit cast, op: enum lendle_cast, a
  LENDLE_N_BINARY,    // op: enum lendle_binop, a, b
  LENDLE_N_COND,      // a ? : b (a = true value, b = false value)
  LENDLE_N_CALL,      // sig (-1: not a direct call), list = arguments
  LENDLE_N_STRING,    // string literal
  LENDLE_N_INITLIST,  // list = initializers
  LENDLE_N_COMPLIT,   // compound literal, a = initializer
  LENDLE_N_SCALAR,    // number / character literal, sizeof
  LENDLE_N_IMPLICIT,  // implicit value initialization (zero)
  LENDLE_N_FULL,      // wrapper with no effect of its own, a
  LENDLE_N_DECL,      // declaration statement: list = (var, init node or -1)...;
                  // var = the declared variable if there is just one
  LENDLE_N_RETURN,    // return statement, a = value or -1
};

enum lendle_unop { LENDLE_U_OTHER, LENDLE_U_ADDR, LENDLE_U_DEREF, LENDLE_U_INCDEC };
enum lendle_binop { LENDLE_B_OTHER, LENDLE_B_ASSIGN, LENDLE_B_COMPOUND, LENDLE_B_COMMA, LENDLE_B_ADDITIVE, LENDLE_B_EQ, LENDLE_B_NE };
enum lendle_cast {
  LENDLE_C_OTHER, LENDLE_C_LTOR, LENDLE_C_DECAY, LENDLE_C_NULL, LENDLE_C_FUNC, LENDLE_C_NOOP,
  LENDLE_C_LBITCAST, LENDLE_C_BITCAST, LENDLE_C_PTRTOINT, LENDLE_C_PTRTOBOOL,
};

enum lendle_node_flag {
  LENDLE_F_NPC = 1,        // a null pointer constant
  LENDLE_F_INT = 2,        // integer type
  LENDLE_F_PTR = 4,        // pointer type
  LENDLE_F_ASSIGN_LHS = 8, // VAR: the left side of a plain assignment
  LENDLE_F_DEREF_BASE = 16, // only used as the base of *p, p->f or p[i]
  LENDLE_F_DISCARDED = 32, // CALL: the result is thrown away
  LENDLE_F_ICONST = 64,    // an integer constant expression: its value is ival
  LENDLE_F_NONNEG = 128,   // an integer that is not negative by its type ((ssize_t)n, n a size_t)
};

enum lendle_node_flag2 {
  // ICAST LTOR: the value of a statement expression, read from a variable
  // declared in it ({ T t = ...; t; }): moved out as the variable ends
  LENDLE_F2_YIELD = 1,
  // INDEX: the index isn't the constant 0 (a pointer indexed so points to
  // more than one element)
  LENDLE_F2_INDEXED = 2,
  // OTHER: va_arg(ap, T)
  LENDLE_F2_VAARG = 4,
  // OTHER: an __atomic_* / __c11_atomic_* builtin on a pointer or struct
  // object (a: the pointer argument)
  LENDLE_F2_ATOMIC = 8,
  // INDEX: the index is an integer constant, ival; BINARY (+, -, +=, -=)
  // on a pointer and an integer: the integer is a constant, and ival is
  // the offset it makes (negated for -)
  LENDLE_F2_KONST = 16,
  // written in the body of a macro from a system header (isdigit's table
  // lookup, putc_unlocked's buffer pointer): trusted for bounds, like the
  // header's functions
  LENDLE_F2_SYSMACRO = 32,
  // INDEX, or BINARY + / - on a pointer and an integer: the integer is a
  // counting loop's variable (plus or minus a constant) inside that loop's
  // body, so it is always between ilo and ival (both included)
  LENDLE_F2_LOOP = 64,
};

struct lendle_node {
  uint8_t kind;  // enum lendle_node_kind
  uint8_t op;
  uint8_t flags; // enum lendle_node_flag
  uint8_t flags2; // enum lendle_node_flag2
  lendle_id type;    // -1 for statements
  lendle_loc loc;    // where it begins
  lendle_id a, b;
  lendle_id var;
  lendle_id field;   // MEMBER: the field; COND: the test, when it is a status (a local or a call)
  lendle_id sig;
  lendle_id free_sig; // ICAST LTOR: signature of the call it is an argument of
  int32_t ilo;        // LENDLE_F2_LOOP: the smallest value (saturated)
  struct lendle_list list;
  int64_t ival; // LENDLE_F_ICONST: the value
};

struct lendle_nodes {
  const struct lendle_node *ref(static) v;
  uint32_t n;
} slice(v, n);

enum lendle_elem_kind { LENDLE_E_STMT, LENDLE_E_END };

// LENDLE_E_STMT evaluates node. LENDLE_E_END ends var's storage at loc
// (triggered = it ends because a statement or scope ends).
struct lendle_elem {
  uint8_t kind;
  bool triggered;
  lendle_id node;
  lendle_id var;
  lendle_loc loc;
};

struct lendle_elems {
  const struct lendle_elem *ref(static) v;
  uint32_t n;
} slice(v, n);

struct lendle_block {
  struct lendle_elems elems;
  struct lendle_list succs; // block ids, -1 for an unreachable edge
  struct lendle_list preds; // block ids, -1 for an unreachable edge
  lendle_loc first_loc;     // first statement in the block, 0 if none
  lendle_loc term_loc;      // its terminator statement, 0 if none
  bool no_return;
  // The branch condition tests a pointer against null:
  // null_node is the pointer, null when the condition is null_when_true.
  lendle_id null_node;
  bool null_when_true;
  // The branch condition compares a value with a constant: on the first
  // successor (the true edge), cond_node REL cond_k holds; on the second,
  // its negation. cond_node is a variable or a call (a status). For a
  // switch, cond_rel is REL_NONE and case_kind[k] says what successor k is
  // (0: unknown, 1: case case_k[k], 2: default, after the cases case_k[]
  // of kind 1); both have one per successor (none if it isn't a switch).
  lendle_id cond_node;
  uint8_t cond_rel;
  int64_t cond_k;
  struct lendle_i64s case_k;
  struct lendle_bytes case_kind;
};

struct lendle_blocks {
  const struct lendle_block *ref(static) v;
  uint32_t n;
} slice(v, n);

struct lendle_fn {
  lendle_id name;
  lendle_id sig;
  lendle_loc rbrace;
  struct lendle_list params; // var ids
  struct lendle_vars vars; // in a fixed order (see Lower.cpp)
  struct lendle_nodes nodes;
  struct lendle_blocks blocks;
  lendle_id entry, exit;
  // bounds are checked in this body (unless --no-bounds or #pragma lendle
  // no_bounds)
  bool bounds;
  // slice_impl(...): the slice types (records) it implements; its body is
  // trusted for indexing and pointer arithmetic
  struct lendle_list impls;
};

struct lendle_fns {
  const struct lendle_fn *ref(static) v;
  uint32_t n;
} slice(v, n);

struct lendle_strs {
  const char *ref(static) const *ref(static) v;
  uint32_t n;
} slice(v, n);

struct lendle_tu {
  struct lendle_strs strs;
  struct lendle_types types;
  struct lendle_records records;
  struct lendle_fields fields;
  struct lendle_sigs sigs;
  struct lendle_decls decls;
  struct lendle_fns fns;
  // by location id: 1 inside unsafe { } (no diagnostics), 2 in an unsafe
  // statement (only what unsafe permits: lendle_unsafe_permits)
  struct lendle_bytes loc_unchecked;
  // A function converted to a function pointer type, as triples (location,
  // the function's signature, the pointer type's signature).
  struct lendle_list fnconv;
};

// Diagnostics, in the order the core reports them.
enum lendle_diag_kind {
  // ownership
  LENDLE_D_UseMoved, LENDLE_D_UseFreed, LENDLE_D_UseUninit, LENDLE_D_DoubleFree, LENDLE_D_Leak, LENDLE_D_LeakMaybe,
  LENDLE_D_LeakParam, LENDLE_D_Overwrite, LENDLE_D_FreeLeaksField, LENDLE_D_MovePartial,
  LENDLE_D_BorrowPartial, LENDLE_D_OwnArith,
  LENDLE_D_MoveOutOfRef, LENDLE_D_MovedOutOfBorrow, LENDLE_D_MovedOutOfBorrowLocal,
  LENDLE_D_UninitAtReturn, LENDLE_D_DropAtReturn, LENDLE_D_ClearAtReturn, LENDLE_D_ClearNotNull,
  LENDLE_D_StatusKept, LENDLE_D_StatusNotTaken, LENDLE_D_StatusOutSet, LENDLE_D_StatusConvention, LENDLE_D_InitLeaks, LENDLE_D_FnPtrMismatch,
  LENDLE_D_OwnFromBorrow, LENDLE_D_OwnFromRaw, LENDLE_D_OwnFromUnannotated, LENDLE_D_OwnerAsPlainPP,
  LENDLE_D_OwnTempDiscarded, LENDLE_D_OwnTempBorrowed, LENDLE_D_VoidOwnFields,
  LENDLE_D_AllocFields, LENDLE_D_ZallocNotZero, LENDLE_D_OwnTempTakenOnOne,
  // borrows
  LENDLE_D_UseWhileMut, LENDLE_D_AssignBorrowed, LENDLE_D_MoveBorrowed, LENDLE_D_FreeBorrowed,
  LENDLE_D_SharedWhileMut, LENDLE_D_MutWhileShared, LENDLE_D_MutTwice, LENDLE_D_NotLongEnough,
  LENDLE_D_ArgMutTwice, LENDLE_D_ArgMutShared, LENDLE_D_MutFromRef, LENDLE_D_MutFromRefResult, LENDLE_D_AssignThroughRef,
  LENDLE_D_ReturnLocal, LENDLE_D_ReturnOwnedLocal, LENDLE_D_ReturnLtMismatch, LENDLE_D_ReturnRegion,
  LENDLE_D_StoreLocal, LENDLE_D_StoreOwnedLocal, LENDLE_D_StoreLtMismatch, LENDLE_D_StoreRegion,
  LENDLE_D_StoreOutLt,
  LENDLE_D_StaticLocal, LENDLE_D_StaticOwned, LENDLE_D_StaticLt, LENDLE_D_StaticRegion,
  LENDLE_D_RegionNeedLocal, LENDLE_D_RegionNeedOwned, LENDLE_D_RegionNeedLt, LENDLE_D_RegionArenaKept,
  // regions
  LENDLE_D_RegionReleased, LENDLE_D_RegionUnknown, LENDLE_D_RegionAlreadyReleased,
  LENDLE_D_RegionMismatch, LENDLE_D_RegionOpenAtReturn,
  // declarations
  LENDLE_D_NeedAnn, LENDLE_D_UndeclaredLt, LENDLE_D_ElideFail, LENDLE_D_ElideNoInput,
  LENDLE_D_ElideSeveral, LENDLE_D_ReturnOwnNeedsOwn, LENDLE_D_FieldLtArgs, LENDLE_D_RedeclMismatch,
  LENDLE_D_StatusNoPred, LENDLE_D_StatusNoEffect, LENDLE_D_AllocNoParam, LENDLE_D_TieBad,
  // limits
  LENDLE_D_GaveUp,
  // fail closed: what lendle can't name is an error, never silence
  LENDLE_D_Untracked, LENDLE_D_UntrackedStore, LENDLE_D_UntrackedEffect, LENDLE_D_UntrackedType,
  LENDLE_D_AnnArg, LENDLE_D_UntrackedFnConv, LENDLE_D_RepointedParam, LENDLE_D_NestDepth,
  LENDLE_D_VariadicOwner, LENDLE_D_UntrackedAtomic, LENDLE_D_ResultNotStored,
  LENDLE_D_OutNotResult, LENDLE_D_RawDeref, LENDLE_D_RawConvert, LENDLE_D_RawMixed,
  LENDLE_D_RawSlot, LENDLE_D_MayKeep, LENDLE_D_MayKeepVa,
  // bounds: indexing and pointer arithmetic outside a slice type
  LENDLE_D_BoundsIndex, LENDLE_D_BoundsArith, LENDLE_D_BoundsConst, LENDLE_D_BoundsArrayVar,
  LENDLE_D_BoundsSlicePtr, LENDLE_D_SliceField, LENDLE_D_BoundsLoop,
  // notes
  LENDLE_N_MovedHere, LENDLE_N_FreedHere, LENDLE_N_BorrowHere, LENDLE_N_UsedLater, LENDLE_N_DeclaredHere,
  LENDLE_N_AllocHere, LENDLE_N_RegionOpened, LENDLE_N_Info,
  LENDLE_D_Count
};

// Where diagnostics go: emit(ctx, kind, loc, nargs, arg0, arg1). The
// strings only live for the duration of the call. ctx is the caller's
// opaque context (ref(static) in lendle_options), only lent to the
// callback; what the callback does with what it points to is its own
// business, like a Cell's contents.
typedef void (*lendle_emit_fn)(void *ref(_) ctx, int kind, lendle_loc loc, int nargs,
                               const char *a0, const char *a1);

struct lendle_options {
  lendle_emit_fn emit;
  void *ref(static) ctx;
  bool debug;   // dump per-block states to stderr
  bool profile; // print where the time went to stderr
};

// Check a translation unit. Returns the number of errors reported.
int lendle_check(const struct lendle_tu *tu, const struct lendle_options *opts);

// Print the IR (lendle --dump-ir).
void lendle_dump_ir(const struct lendle_tu *tu);

#ifdef __cplusplus
}
#endif
