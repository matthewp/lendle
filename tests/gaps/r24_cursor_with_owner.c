// r24 (third trial): a packed buffer's cursors. `p = bk_next(bk, p)` and
// `bk = bk_insert(bk, p, &p)` pass a buffer together with a cursor into
// it, and the insert hands the buffer back (maybe reallocated) with a
// fresh cursor into the new one. Without a way to say "p points into
// bk", the trial's form can't be annotated soundly: the cursor conflicts
// with its owner, and a borrow can't outlive the move of bk into the
// call. ref(bk) ties the cursor to what bk points to (also when bk is
// own); ref(return) says the out cursor borrows from the result.
#include <stdlib.h>
#include "lendle.h"

void use(const unsigned char *p);
unsigned char *own bk_new(void);
void bk_free(unsigned char *own bk);
unsigned char *bk_first(unsigned char *ref(_) bk);

// the trial's form: nothing ties the cursor to the buffer
unsigned char *bk_next0(unsigned char *bk, unsigned char *p); // expect-error: cannot infer which parameter the pointer returned by 'bk_next0' borrows from
unsigned char *own bk_insert0(unsigned char *own bk, unsigned char *p, unsigned char **newp);

void before(void) {
  unsigned char *bk = bk_new();
  unsigned char *p = bk_first(bk);
  p = bk_next0(bk, p); // expect-error: cannot borrow 'p' as mutable: it is a shared reference // expect-error: cannot borrow '*bk' as mutable because another argument of the same call borrows it
  bk = bk_insert0(bk, p, &p); // expect-error: cannot move out of 'bk' because it is borrowed // expect-error: cannot borrow 'p' as mutable: it is a shared reference
  use(p);
  bk_free(bk);
}

// with ties: clean
unsigned char *bk_next(unsigned char *ref(_) bk, unsigned char *ref(bk) p);
unsigned char *own bk_insert(unsigned char *own bk, unsigned char *ref(bk) p,
                             unsigned char *ref(return) *uninit newp);

void after(void) {
  unsigned char *bk = bk_new();
  unsigned char *p = bk_first(bk);
  p = bk_next(bk, p);
  bk = bk_insert(bk, p, &p);
  use(p);
  bk_free(bk);
}

// still rejected: a second cursor into the old buffer (Rust: the move
// of bk ends every borrow of it)
void stale(void) {
  unsigned char *bk = bk_new();
  unsigned char *p = bk_first(bk);
  unsigned char *q = bk_next(bk, p);
  bk = bk_insert(bk, p, &p); // expect-error: cannot move out of 'bk' because it is borrowed
  use(q);
  bk_free(bk);
}

// still rejected: the new cursor after the buffer is freed
void freed(void) {
  unsigned char *bk = bk_new();
  unsigned char *p = bk_first(bk);
  bk = bk_insert(bk, p, &p);
  bk_free(bk); // expect-error: cannot move out of 'bk' because it is borrowed
  use(p);
}
