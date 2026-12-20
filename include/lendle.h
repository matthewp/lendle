// Lendle annotations. Under the checker (__LENDLE__) they become clang
// attributes and pragmas that lendle reads; in a normal build they are
// empty, so annotated code compiles to the same machine code.
//
// Every file is checked by default (system headers are trusted). Opt out:
//   #pragma lendle unsafe(file)   the whole file: not checked, trusted
//   unsafe int f(...) { ... }      one function: body not checked, signature trusted
//   unsafe { ... }                 one block: no diagnostics inside
//
// T *uninit p    an init function's parameter: it fills every owned field
// T *drop p      a destructor's parameter: it frees every owned field
// T *own *uninit an out-only owned out-parameter
#ifdef __LENDLE__
  #define own        [[clang::annotate_type("lendle.own")]]
  #define ref(a)     [[clang::annotate_type("lendle.ref", #a)]]
  #define mut(a)     [[clang::annotate_type("lendle.mut", #a)]]
  #define uninit     [[clang::annotate_type("lendle.uninit")]]
  #define drop       [[clang::annotate_type("lendle.drop")]]
  #define lifetimes(...) [[clang::annotate("lendle.lt", #__VA_ARGS__)]]
  #define unsafe     _Pragma("lendle unsafe")
  #define unchecked  _Pragma("lendle unchecked") // deprecated: use unsafe
#else
  #define own
  #define ref(a)
  #define mut(a)
  #define uninit
  #define drop
  #define lifetimes(...)
  #define unsafe
  #define unchecked
#endif
#ifdef __LENDLE__
  #define LT(name, ...) name [[clang::annotate_type("lendle.args", #__VA_ARGS__)]]
  #define region_mark    [[clang::annotate("lendle.region_mark")]]
  #define region_release [[clang::annotate("lendle.region_release")]]
#else
  #define LT(name, ...) name
  #define region_mark
  #define region_release
#endif
