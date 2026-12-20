// c02 (cgull trial, Lendle bug 2, soundness): ref(region) parameters and
// fields accepted borrows of stack locals, while ref(static) ones rejected
// them. In cgull, a stack buffer handed to cg_fetch_set_body and sent after
// the function returned wasn't caught. A local doesn't live as long as the
// region, so it is rejected now, like 'static.
#include <stddef.h>
#include "lendle.h"

typedef struct { const char *ref(region) name; } pr;
typedef struct { const char *ref(static) name; } ps;
void add_r(pr *p, const char *ref(region) name) { p->name = name; }
void add_s(ps *p, const char *ref(static) name) { p->name = name; }
pr gr;
ps gs;
void bad_r(void) { char local[4] = "x"; add_r(&gr, local); } // expect-error: a 'region' borrow is needed here, but this one borrows local variable 'local'
void bad_s(void) { char local[4] = "x"; add_s(&gs, local); } // expect-error: a 'static' borrow is needed here, but this one borrows local variable 'local'
void bad_r2(pr *p) { char local[4] = "x"; add_r(p, local); } // expect-error: a 'region' borrow is needed here, but this one borrows local variable 'local'
void bad_r3(pr *p) { char local[4] = "x"; p->name = local; } // expect-error: a 'region' borrow is needed here, but this one borrows local variable 'local'
