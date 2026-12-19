// KNOWN (README: no setjmp/longjmp).
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

static jmp_buf jb;

void jump(void) {
  char *p = strdup("x");
  if (setjmp(jb)) {
    puts(p); // use after free, reached by longjmp // known-gap: use of 'p' after it was freed
    return;  // (lendle reports only "'p' leaks" here) // expect-error: 'p' leaks
  }
  free(p);
  longjmp(jb, 1);
}
