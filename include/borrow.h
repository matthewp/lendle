#ifdef __BORROWCK__
  #define own        [[clang::annotate_type("bc.own")]]
  #define ref(a)     [[clang::annotate_type("bc.ref", #a)]]
  #define mut(a)     [[clang::annotate_type("bc.mut", #a)]]
  #define lifetimes(...) [[clang::annotate("bc.lt", #__VA_ARGS__)]]
  #define unchecked  _Pragma("bc unchecked")
#else
  #define own
  #define ref(a)
  #define mut(a)
  #define lifetimes(...)
  #define unchecked
#endif
#ifdef __BORROWCK__
  #define LT(name, ...) name [[clang::annotate_type("bc.args", #__VA_ARGS__)]]
  #define region_mark    [[clang::annotate("bc.region_mark")]]
  #define region_release [[clang::annotate("bc.region_release")]]
#else
  #define LT(name, ...) name
  #define region_mark
  #define region_release
#endif
