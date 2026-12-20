// c12 (found while fixing c02/c03, still open): a 'region' borrow read out
// of a field of a struct passed in carries no region. The loans of what a
// parameter's struct holds are only known for its declared lifetimes, and
// 'region isn't one, so `p->name` here looks like it borrows nothing: it
// can be kept in a 'static place. (Returning it under the struct's own
// lifetime is fine: the region outlives the struct.)
#include <stddef.h>
#include "lendle.h"

typedef struct { const char *ref(region) name; } pr;
static const char *ref(static) saved;

void keep_name(const pr *p) {
  saved = p->name; // known-gap: a 'static' borrow is needed here, but this one has lifetime 'region'
}

const char *name_of(const pr *p) { return p->name; }
