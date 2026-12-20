// d04 BY DESIGN (README: system headers are trusted, "anything with
// #pragma clang system_header" included): a GNU line marker with flag 3
// (`# 1 "name" 3`) also starts a system header, in the middle of a .c
// file. Everything up to the next marker is trusted, not checked, with no
// note. Preprocessed sources (`cc -E`, ccache, creduce, distcc inputs) are
// full of these markers, so running lendle on a .i file checks only the
// parts that came from the project's own files, and a marker with the
// wrong flag hides code. Worth a line in the README, or a
// --no-system-markers switch.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

void before(char *own p) {
  free(p);
  free(p); // expect-error: double free of 'p'
}
# 1 "generated/table.h" 3
void hidden(char *own p) {
  free(p);
  free(p); // not checked: "system header" // known-gap: double free of 'p'
}
# 26 "d04_linemarker_system_header.c"
int main(int argc, char **argv) {
  (void)argv;
  if (argc > 1)
    hidden(malloc(4));
  return 0;
}
