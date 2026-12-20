// r13 (curl trial): a free() wrapper taking `void *own` moves its
// argument; freeing a struct whose fields were dropped needs free's rule
// (the fields are gone, the block is just memory). dealloc_like gives it.
#include <stdlib.h>
#include "lendle.h"

void my_free(void *own p);
dealloc_like void my_free2(void *p);
struct U {
  char *own a;
};
void ufree(struct U *drop u) {
  my_free2(u->a);
}
void cleanup_plain(struct U *own u) {
  ufree(u);
  my_free(u); // expect-error: cannot move 'u' while 'u->a' is moved out
}
void cleanup(struct U *own u) {
  ufree(u);
  my_free2(u);
}
void cleanup2(struct U *own u) {
  ufree(u);
  free(u);
}
