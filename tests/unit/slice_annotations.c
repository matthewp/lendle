// slice(ptr, len) and slice_impl(T) name fields and types; a name that
// doesn't fit is an error, with bounds checking on or off.
#include <stddef.h>
#include "lendle.h"

struct one { int *own p; size_t n; } slice(p); // expect-error: slice(...) takes two field names
struct two { int *own p; size_t n; } slice(q, n); // expect-error: slice(...) names 'q', which isn't a field
struct notptr { int x; size_t n; } slice(x, n); // expect-error: the first field slice(...) names must be the pointer
struct notint { int *own p; double n; } slice(p, n); // expect-error: the second field slice(...) names must be an integer
struct lifetimes(a) slice(ptr, len) before { const char *ref(a) ptr; size_t len; };
typedef struct { char *own ptr; size_t len; } slice(ptr, len) text;
struct plain { int k; };

slice_impl(nosuch) void f1(void); // expect-error: slice_impl(nosuch) names no struct
slice_impl(plain) void f2(void); // expect-error: slice_impl(plain): 'plain' isn't a slice type
slice_impl() void f3(void); // expect-error: slice_impl() needs the slice type it implements
slice_impl(before) void f4(void);
slice_impl(struct before) void f5(void);
slice_impl(text) void f6(void);
slice_impl(struct text) void f7(void); // expect-error: slice_impl(struct text) names no struct
