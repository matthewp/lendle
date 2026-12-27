// Counting loops: in `for (i = k; i < n; i++)`, with k >= 0 and n
// constants, i a local integer that the body leaves alone (no writes, no
// address taken, no label or case to jump in by), an index or offset
// that is i, or i plus or minus a constant, is checked against the
// array's size like a constant one. Anything else stays an error.
// README, "Bounds and slice types".
#include <stddef.h>
#include "lendle.h"

#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))

struct grid { int cells[3][4]; char name[8]; };
struct rec { int vals[4]; };

int g;
void touch(int *p);

// Accepted: the usual spellings.
int counting(struct grid *g, const struct rec *r, int x) {
  int a[8] = {0}, big[16] = {0}, t = 0;
  for (int i = 0; i < 8; i++)
    t += a[i];
  for (size_t i = 0; i < ARRAY_SIZE(a); i++)
    t += a[i];
  for (int i = 0; i < (int)(sizeof a / sizeof a[0]); ++i)
    t += a[i];
  for (int i = 0; i <= 7; i += 1)
    t += a[i];
  for (int i = 0; 8 > i; i++)
    t += a[i] + big[i]; // (a bigger array is fine too)
  int j;
  for (j = 1; j < 8; j++)
    t += a[j - 1] + a[j];
  for (j = 0; j < 7; j++)
    t += a[j + 1] + *(a + j) + j[a];
  for (int row = 0; row < 3; row++)
    for (int col = 0; col < 4; col++)
      t += g->cells[row][col];
  for (int i = 0; i < 8; i++)
    g->name[i] = 0;
  for (int i = 0; i < 4; i++)
    t += r->vals[i];
  for (x = 0; x < 8; x++) // (a parameter, as the variable)
    t += a[x];
  for (int i = 0, n = 3; i < 8; i++) {
    if (a[i] == n)
      break;
    if (a[i] < 0)
      continue;
    switch (a[i]) {
    case 1:
      t += a[i];
      break;
    }
  }
  unsigned char u;
  char chars[256] = {0};
  for (u = 0; u < 255; u++)
    t += chars[u];
  return t;
}

// Out of range: the loop's own numbers say so.
int out_of_range(void) {
  int a[8] = {0}, b[4] = {0}, t = 0;
  for (int i = 0; i <= 8; i++)
    t += a[i]; // expect-error: index into 'a' can be out of bounds: its loop takes the index from 0 to 8, and 'a' has 8 elements
  for (int i = 0; i < 8; i++)
    t += b[i]; // expect-error: index into 'b' can be out of bounds: its loop takes the index from 0 to 7, and 'b' has 4 elements
  for (int i = 0; i < 8; i++)
    t += a[i + 1]; // expect-error: index into 'a' can be out of bounds: its loop takes the index from 1 to 8
  for (int i = 0; i < 8; i++)
    t += a[i - 1]; // expect-error: index into 'a' can be out of bounds: its loop takes the index from -1 to 6
  for (int i = 0; i < 9; i++)
    t += *(a + i); // expect-error: offset from 'a' can be out of bounds: its loop takes the offset from 0 to 8
  return t;
}

// Not a counting loop: the index isn't proved, so it's an error as any
// variable index is.
int not_counting(int x, int n, int *p) {
  int a[8] = {0}, t = 0, i;
  for (i = 0; i < 8; i++) {
    t += a[i]; // expect-error: index into 'a' (8 elements) isn't a constant or a counting loop's variable
    i++;
  }
  for (i = 0; i < 8; i++)
    t += a[i] + ({ i = 9; 0; }); // expect-error: isn't a constant
  for (i = 0; i < 8; i++) {
    t += a[i]; // expect-error: isn't a constant
  in:
    t++;
  }
  if (x)
    goto in;
  switch (x) {
  case 0:
    for (i = 0; i < 8; i++) {
      t += a[i]; // expect-error: isn't a constant
    case 1:
      t++;
    }
  }
  int k;
  touch(&k); // (its address is taken: lendle doesn't follow where it went)
  for (k = 0; k < 8; k++)
    t += a[k]; // expect-error: isn't a constant
  static int s;
  for (s = 0; s < 8; s++)
    t += a[s]; // expect-error: isn't a constant
  for (g = 0; g < 8; g++)
    t += a[g]; // expect-error: isn't a constant
  volatile int v;
  for (v = 0; v < 8; v++)
    t += a[v]; // expect-error: isn't a constant
  signed char c;
  char wide[200] = {0};
  for (c = 0; c < 200; c++) // (c would wrap before reaching 200)
    t += wide[c]; // expect-error: isn't a constant
  for (i = 0; i < n; i++)
    t += a[i]; // expect-error: isn't a constant
  for (i = 0; i < 8; i += 2)
    t += a[i]; // expect-error: isn't a constant
  for (i = 8; i > 0; i--)
    t += a[i - 1]; // expect-error: isn't a constant
  for (i = -1; i < 7; i++)
    t += a[i + 1]; // expect-error: isn't a constant
  for (i = 0, i = 9; i < 8; i++)
    t += a[i]; // expect-error: isn't a constant
  for (i = 0; i < 8 && t; i++)
    t += a[i]; // expect-error: isn't a constant
  for (i = 0; i < 8; i++) {
    int i = 100;
    t += a[i]; // expect-error: isn't a constant
  }
  for (i = 0; i < 8; i++)
    t += a[i * 1]; // expect-error: isn't a constant
  for (i = 0; i < 8; i++)
    t += p[i]; // expect-error: indexing 'p' needs a slice type
  return t;
}

// unsafe before the statement permits an index the loop doesn't prove.
int vouched(void) {
  int a[8] = {0}, t = 0;
  for (int i = 0; i <= 8; i++)
    unsafe t += a[i];
  return t;
}
