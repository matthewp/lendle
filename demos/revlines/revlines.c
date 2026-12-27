// revlines: print stdin's lines in reverse order (like tac), numbered.
//
//   revlines < file.txt
//
// Ownership and lifetimes: the input is one owned buffer; the line table is
// an owned, growable array of `struct line`, whose `start` field borrows
// from the buffer. `struct lifetimes(a) line` declares that lifetime, and
// the table type `struct LT(line, _) *own` carries it, so the checker knows
// the table must not outlive the buffer, and the buffer can't be changed
// or freed while the table is still read.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

// (it walks its text with plain pointers and indexes, which bounds checking
// refuses outside a slice type: this demo is about ownership, so it opts out)
#pragma lendle no_bounds

struct lifetimes(a) line {
  const char *ref(a) start;
  size_t len;
};

static char *own slurp(FILE *in) {
  size_t cap = 128, len = 0;
  char *buf = malloc(cap);
  if (!buf)
    return NULL;
  size_t n;
  while ((n = fread(buf + len, 1, cap - len, in)) > 0) {
    len += n;
    if (len == cap) {
      char *bigger = realloc(buf, cap * 2);
      if (!bigger) {
        perror("realloc");
        exit(1);
      }
      buf = bigger;
      cap *= 2;
    }
  }
  buf[len] = '\0';
  return buf;
}

static void tabs_to_spaces(char *s) {
  for (; *s; s++)
    if (*s == '\t')
      *s = ' ';
}

int main(void) {
  char *text = slurp(stdin);
  if (!text)
    return 1;
  tabs_to_spaces(text); // fine: nothing borrows text yet

  size_t cap = 4, count = 0;
  struct LT(line, _) *lines = malloc(cap * sizeof *lines);
  if (!lines) {
    free(text);
    return 1;
  }
  const char *p = text;
  while (*p) {
    const char *nl = strchr(p, '\n');
    size_t len = nl ? (size_t)(nl - p) : strlen(p);
    if (count == cap) {
      cap *= 2;
      struct LT(line, _) *bigger = realloc(lines, cap * sizeof *lines);
      if (!bigger) {
        perror("realloc");
        exit(1);
      }
      lines = bigger;
    }
    lines[count].start = p;
    lines[count].len = len;
    count++;
    p = nl ? nl + 1 : p + len;
  }

#ifdef BUG_MUTATE_WHILE_TABLE
  tabs_to_spaces(text); // expect-error(BUG_MUTATE_WHILE_TABLE): cannot borrow 'text[]' as mutable because it is also borrowed as shared
#endif
  for (size_t i = count; i-- > 0;)
    printf("%3zu  %.*s\n", i + 1, (int)lines[i].len, lines[i].start);

#ifdef BUG_TABLE_OUTLIVES_TEXT
  free(text); // expect-error(BUG_TABLE_OUTLIVES_TEXT): cannot free 'text' because it is borrowed
  printf("first: %.*s\n", (int)lines[0].len, lines[0].start);
  free(lines);
  return 0;
#endif

  free(lines);
#ifndef BUG_LEAK_TEXT
  free(text);
#endif
  return 0; // expect-error(BUG_LEAK_TEXT): 'text' leaks
}
