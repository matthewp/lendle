// Lendle annotations. Under the checker (__LENDLE__) they become clang
// attributes and pragmas that lendle reads; in a normal build they are
// empty, so annotated code compiles to the same machine code.
//
// Every file is checked by default (system headers are trusted). Opt out:
//   #pragma lendle unsafe(file)   the whole file: not checked, trusted
//   unsafe int f(...) { ... }      one function: body not checked, signature trusted
//   unsafe { ... }                 one block: no diagnostics inside
//   unsafe stmt;                   one statement of a block, the same (a
//                                  declaration stays in scope after it)
//
// T *uninit p    an init function's parameter: it fills every owned field
// T *drop p      a destructor's parameter: it frees every owned field
// T *own *uninit an out-only owned out-parameter
// T *clear p     a reset function's parameter: it frees every owned field
//                and leaves it NULL (the struct stays usable, empty)
//
// T *raw p       a raw pointer: not an owner, not a borrow (no loan, no
//                lifetime, no duties). Copying, comparing and storing it
//                are checked code; dereferencing it, or making a borrow or
//                an owner of it, needs unsafe (a block, or `unsafe` before
//                one statement). For back links: prev, tail, parent.
//
// Borrows tied to a parameter or the result (docs/core.md):
//   ref(p) / mut(p)   p a parameter's name: borrows from what p points to
//                     (p's lifetime; for an owned p, the memory the
//                     callee takes with it: a cursor into p's buffer)
//   ref(return)       on what an out-parameter points to (T *ref(return)
//                     *out, struct LT(s, return) *out): borrows from the
//                     result (an owned one: the memory the caller gets back)
//   ref(p, return)    an in/out cursor (T *ref(p, return) *cur): comes in
//                     borrowing owned parameter p, leaves borrowing the result
//
// Status-correlated effects (see the README):
//   ok_if(K) / ok_unless(K)   before a function: it succeeds when its result
//                             is (is not) K; a pointer result succeeds when
//                             it isn't NULL
//   on_ok / on_err            after a parameter's other annotations: its
//                             effect (own: taken, T *own *uninit: written,
//                             drop/clear: released, uninit: filled) happens
//                             only when the call succeeds (fails)
//
// Allocator wrappers, before a function (Rust's GlobalAlloc):
//   alloc_like    returns new owned memory, like malloc (or strdup, fopen)
//   zalloc_like   ...zeroed, like calloc
//   realloc_like  like realloc: takes its first owned (or pointer)
//                 parameter when the result isn't NULL
//   dealloc_like  like free: frees its first owned (or pointer) parameter
//   Other parameters (__FILE__, __LINE__, a context) are only lent for the
//   call.
//
// Bounds (checked by default): indexing and pointer arithmetic are errors
// outside a slice type's own functions ([bounds]), except an index into a
// fixed-size array that is a constant, or the variable of a counting loop
// (for (i = 0; i < N; i++) with constants, i left alone in the body), in
// range. p - q (two pointers) is fine. Turn it off:
//   #pragma lendle no_bounds      for the file it is written in
//   lendle --no-bounds            for every file, except one with
//                                 #pragma lendle bounds
//   struct buf { char *ptr; size_t len; } slice(ptr, len);
//                 a slice type: ptr points to len elements (ptr may also
//                 be an array field: a fixed-size buffer, or a flexible
//                 array member)
//   slice_impl(buf) char buf_get(const struct buf *b, size_t i) { ... }
//                 before a function: one of the type's own functions (a
//                 struct tag or typedef name; several allowed). It may
//                 index and offset any pointer (it is trusted for bounds,
//                 so it checks the index itself), and set the type's
//                 pointer and length, which are read-only elsewhere
//                 ([slice-field]) so that len, which the getters check
//                 against, stays true. Ownership and borrows are still
//                 checked.
#ifdef __LENDLE__
  #define own        [[clang::annotate_type("lendle.own")]]
  #define ref(...)   [[clang::annotate_type("lendle.ref", #__VA_ARGS__)]]
  #define mut(...)   [[clang::annotate_type("lendle.mut", #__VA_ARGS__)]]
  #define uninit     [[clang::annotate_type("lendle.uninit")]]
  #define drop       [[clang::annotate_type("lendle.drop")]]
  #define clear      [[clang::annotate_type("lendle.clear")]]
  #define raw        [[clang::annotate_type("lendle.raw")]]
  #define on_ok      [[clang::annotate_type("lendle.on_ok")]]
  #define on_err     [[clang::annotate_type("lendle.on_err")]]
  #define lifetimes(...) [[clang::annotate("lendle.lt", #__VA_ARGS__)]]
  #define unsafe     _Pragma("lendle unsafe")
  #define unchecked  _Pragma("lendle unchecked") // deprecated: use unsafe
#else
  #define own
  #define ref(...)
  #define mut(...)
  #define uninit
  #define drop
  #define clear
  #define raw
  #define on_ok
  #define on_err
  #define lifetimes(...)
  #define unsafe
  #define unchecked
#endif
#ifdef __LENDLE__
  #define LT(name, ...) name [[clang::annotate_type("lendle.args", #__VA_ARGS__)]]
  #define region_mark    [[clang::annotate("lendle.region_mark")]]
  #define region_release [[clang::annotate("lendle.region_release")]]
  #define ok_if(k)       [[clang::annotate("lendle.ok_if", (k))]]
  #define ok_unless(k)   [[clang::annotate("lendle.ok_unless", (k))]]
  #define alloc_like     [[clang::annotate("lendle.alloc_like")]]
  #define zalloc_like    [[clang::annotate("lendle.zalloc_like")]]
  #define realloc_like   [[clang::annotate("lendle.realloc_like")]]
  #define dealloc_like   [[clang::annotate("lendle.dealloc_like")]]
  // (a GNU attribute: it may follow the struct's closing brace)
  #define slice(...)     __attribute__((annotate("lendle.slice", #__VA_ARGS__)))
  #define slice_impl(...) [[clang::annotate("lendle.slice_impl", #__VA_ARGS__)]]
#else
  #define LT(name, ...) name
  #define region_mark
  #define region_release
  #define ok_if(k)
  #define ok_unless(k)
  #define alloc_like
  #define zalloc_like
  #define realloc_like
  #define dealloc_like
  #define slice(...)
  #define slice_impl(...)
#endif
