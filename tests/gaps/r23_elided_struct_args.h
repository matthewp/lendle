// r23's header: the contract, with the struct's lifetime written out.
#include "lendle.h"
typedef struct lifetimes(a) ent {
  const char *ref(a) s;
  int n;
} ent;
lifetimes(a) void fill(const char *ref(a) src, LT(ent, a) *e);
int count(ent *ref(_) es, int n);
