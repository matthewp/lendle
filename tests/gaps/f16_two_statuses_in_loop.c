// f16 FALSE POSITIVE: two statuses carried round a loop. One status local
// that starts from a constant and is tested at the top of the next
// iteration works (README: "a loop starting from result = OK"), and two
// statuses in straight-line code work, but two pending at the loop's back
// edge don't: one of the out-parameters "may leak" and is "passed as
// uninit while it still holds an owned pointer".
// Rust: two Option<String> slots refilled each turn.
// FIXED (restructure): a join merges every status variable's sides, not
// only the first one's. (BUG_KEEP_R: the leak is still caught.)
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

ok_if(0) int next_line(int from, char *own *uninit on_ok out) {
  static int turn;
  if (++turn % (from + 3) == 0)
    return -1;
  char *own p = strdup(from ? "right" : "left");
  if (!p)
    return -1;
  *out = p;
  return 0;
}

// keeps the latest line from each side
void poll(int rounds) {
  char *own l = NULL;
  char *own r = NULL;
  int lrc = 1, rrc = 1;
  while (rounds--) {
    if (lrc == 0) {
      free(l);
      l = NULL;
    }
    lrc = next_line(0, &l);
#ifndef BUG_KEEP_R
    if (rrc == 0) {
      free(r);
      r = NULL;
    }
#endif
    rrc = next_line(1, &r); // expect-error(BUG_KEEP_R): passing 'r' as uninit leaks 'r', which still holds an owned pointer
    if (lrc == 0 && rrc == 0)
      printf("%s %s\n", l, r);
  }
  if (lrc == 0)
    free(l);
  if (rrc == 0)
    free(r);
} // expect-error(BUG_KEEP_R): 'r' may leak

int main(void) {
  poll(7);
  return 0;
}
