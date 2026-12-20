// c07 (cgull trial, false positive 4): a user allocator's result wasn't
// fresh memory. `struct q *own q = xmalloc(sizeof *q); *q = (struct
// q){0};` gave "assigning to 'q->s' leaks the owned pointer it held": only
// libc's malloc and calloc started with uninitialized owned fields. In
// cgull: 3 sites (cg_fetch_new, jnew, cg_d1_prepare), each in a one-line
// unsafe block. Now a 'void *own' result from a call given no owner is
// fresh (and a checked function may not return typed owners that way).
#include <stdlib.h>
#include "lendle.h"

struct q { char *own s; int n; };
void *own xrealloc(void *own p, size_t n);
void *own xmalloc(size_t n);
struct q *own a(void) { struct q *own q = xrealloc(NULL, sizeof *q); *q = (struct q){0}; return q; }
struct q *own b(void) { struct q *own q = xmalloc(sizeof *q); q->s = NULL; return q; }
struct q *own c(void) { struct q *own q = malloc(sizeof *q); *q = (struct q){0}; return q; }
