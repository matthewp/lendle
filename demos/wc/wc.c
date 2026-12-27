// wc: count lines, words and bytes on stdin, and report the longest word.
//
//   wc < file.txt
//
// Ownership: the whole input lives in one owned buffer that grows with
// realloc. longest_word returns a borrow into that buffer, so the buffer
// can't be freed or modified while the result is still in use.
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

// (it walks its text with plain pointers and indexes, which bounds checking
// refuses outside a slice type: this demo is about ownership, so it opts out)
#pragma lendle no_bounds

// Read all of `in` into a NUL-terminated buffer the caller owns.
static char *own read_all(FILE *in, size_t *out_len) {
  size_t cap = 64, len = 0;
  char *buf = malloc(cap);
  if (!buf)
    return NULL;
  for (;;) {
    if (cap - len < 2) {
      cap *= 2;
      char *bigger = realloc(buf, cap);
      if (!bigger) {
        perror("realloc");
        exit(1);
      }
#ifdef BUG_STALE_AFTER_REALLOC
      buf[len] = '\0'; // expect-error(BUG_STALE_AFTER_REALLOC): use of moved value 'buf'
      free(bigger);
      return NULL;
#endif
      buf = bigger;
    }
    size_t n = fread(buf + len, 1, cap - len - 1, in);
    if (n == 0)
      break;
    len += n;
  }
  buf[len] = '\0';
  *out_len = len;
  return buf;
}

struct counts {
  size_t lines, words, bytes;
};

static struct counts count(const char *text, size_t len) {
  struct counts c = {0, 0, len};
  int in_word = 0;
  for (size_t i = 0; i < len; i++) {
    unsigned char ch = (unsigned char)text[i];
    if (ch == '\n')
      c.lines++;
    if (isspace(ch)) {
      in_word = 0;
    } else if (!in_word) {
      in_word = 1;
      c.words++;
    }
  }
  return c;
}

// The longest run of letters in text: a borrow of text, with its length.
lifetimes(a) static const char *ref(a)
longest_word(const char *ref(a) text, size_t *out_len) {
  size_t best = 0, best_len = 0, i = 0;
  while (text[i]) {
    while (text[i] && !isalpha((unsigned char)text[i]))
      i++;
    size_t start = i;
    while (isalpha((unsigned char)text[i]))
      i++;
    if (i - start > best_len) {
      best = start;
      best_len = i - start;
    }
  }
  *out_len = best_len;
#ifdef BUG_RETURN_LOCAL
  char word[64];
  memcpy(word, text + best, best_len < 63 ? best_len : 63);
  return word; // expect-error(BUG_RETURN_LOCAL): returning a reference to local variable 'word'
#else
  return text + best;
#endif
}

static void upcase(char *s) {
  for (; *s; s++)
    *s = (char)toupper((unsigned char)*s);
}

int main(void) {
  size_t len = 0;
  char *buf = read_all(stdin, &len);
  if (!buf) {
    fprintf(stderr, "out of memory\n");
    return 1;
  }
  struct counts c = count(buf, len);
  printf("%zu lines, %zu words, %zu bytes\n", c.lines, c.words, c.bytes);
  if (c.words == 0) {
#ifndef BUG_LEAK_EMPTY
    free(buf);
#endif
    return 0; // expect-error(BUG_LEAK_EMPTY): 'buf' leaks
  }

  size_t wlen;
  const char *w = longest_word(buf, &wlen);
#ifdef BUG_FREE_WHILE_BORROWED
  free(buf); // expect-error(BUG_FREE_WHILE_BORROWED): cannot free 'buf' because it is borrowed
  printf("longest word: %.*s (%zu letters)\n", (int)wlen, w, wlen);
  return 0;
#endif
#ifdef BUG_MUTATE_WHILE_BORROWED
  upcase(buf); // expect-error(BUG_MUTATE_WHILE_BORROWED): cannot borrow '*buf' as mutable because it is also borrowed as shared
#endif
  printf("longest word: %.*s (%zu letters)\n", (int)wlen, w, wlen);

  // w is dead now, so buf may be changed again.
  upcase(buf);
  w = longest_word(buf, &wlen);
  printf("shouted: %.*s\n", (int)wlen, w);
  free(buf);
#ifdef BUG_DOUBLE_FREE
  free(buf); // expect-error(BUG_DOUBLE_FREE): double free of 'buf'
#endif
  return 0;
}
