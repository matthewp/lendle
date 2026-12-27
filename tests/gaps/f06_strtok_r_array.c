// f06 FALSE POSITIVE: tokens from strtok_r collected in an array. Each token is
// taken to borrow `save` mutably (the result of a trusted call borrows every
// argument), so the next strtok_r(NULL, .., &save) conflicts with the kept tokens.
#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <string.h>
#include "lendle.h"

// (not a bounds test: its indexing and pointer arithmetic go unchecked)
#pragma lendle no_bounds

// (words holds borrows of line: Rust's fn split<'a>(line: &'a mut str,
// words: &mut [&'a str]); unannotated, words[n] = t is an error since c13)
lifetimes(a) static int split(char *mut(a) line, char *mut(a) words[8]) {
  int n = 0;
  char *save = NULL;
  for (char *t = strtok_r(line, " ", &save); t && n < 8; t = strtok_r(NULL, " ", &save))
    words[n++] = t; // reported on the strtok_r above: cannot borrow 'save' as mutable more than once
  return n;
}

int main(void) {
  char line[] = "one two three";
  char *words[8];
  int n = split(line, words);
  for (int i = 0; i < n; i++)
    puts(words[i]);
  return 0;
}
