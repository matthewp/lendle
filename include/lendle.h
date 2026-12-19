#ifdef __LENDLE__
  #define own        [[clang::annotate_type("lendle.own")]]
  #define ref(a)     [[clang::annotate_type("lendle.ref", #a)]]
  #define mut(a)     [[clang::annotate_type("lendle.mut", #a)]]
  #define lifetimes(...) [[clang::annotate("lendle.lt", #__VA_ARGS__)]]
  #define unchecked  _Pragma("lendle unchecked")
#else
  #define own
  #define ref(a)
  #define mut(a)
  #define lifetimes(...)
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
