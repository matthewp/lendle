// c12 (found while fixing c02/c03, fixed): a 'region' borrow read out of a
// field of a struct passed in carried no region. The loans of what a
// parameter's struct holds were only known for its declared lifetimes, and
// 'region isn't one, so `p->name` here looked like it borrowed nothing: it
// could be kept in a 'static place. Now 'region is an implicit lifetime of
// every function, with a placeholder loan for the region memory a
// parameter reaches. (Returning it under the struct's own lifetime is
// fine: the region outlives the struct.)
#include <stddef.h>
#include "lendle.h"

typedef struct { const char *ref(region) name; } pr;
static const char *ref(static) saved;

void keep_name(const pr *p) {
  saved = p->name; // expect-error: a 'static' borrow is needed here, but this one has lifetime 'region'
}

const char *name_of(const pr *p) { return p->name; }
const char *ref(region) name_r(const pr *p) { return p->name; }
