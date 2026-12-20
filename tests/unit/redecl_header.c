// A header's prototype must carry the annotations its definition has:
// other files see only the header, and are checked against it. (In the
// file with the definition, the definition's annotations win.) Forward
// declarations in the same file needn't repeat them.
#include <stdlib.h>
#include <string.h>
#include "redecl_header.h"

struct fetch { const char *ref(region) body; size_t n; };

void set_body(struct fetch *f, const char *ref(region) data, size_t n) {
  f->body = data;
  f->n = n;
}
char *own make(size_t n) { return malloc(n); }
const char *name_of(const struct fetch *f) { return f->body; }
void forward(char *own p) { free(p); }
lifetimes(a, b) void pick(const char *ref(b) *out, const char *ref(a) s, const char *ref(b) t) {
  *out = t;
  (void)s;
}

static void local_fwd(char *p);
static void local_fwd(char *own p) { free(p); }
void use(void) { local_fwd(malloc(1)); }
