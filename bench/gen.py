#!/usr/bin/env python3
"""Generate annotated C stress inputs for lendle.

    gen.py straight N   one function with N blocks in a row
    gen.py loop N       the same N blocks inside a loop
    gen.py switch N     one switch with N cases, one block per case
    gen.py wide N       N owned buffers all alive at once, then used and freed
    gen.py many N       N copies of a small string-builder module (7 functions each)
"""
import sys

PRE = """#include <stdlib.h>
#include <string.h>
#include "lendle.h"
#pragma lendle checked
static size_t len(const char *ref(_) s) { return strlen(s); }
"""

BLOCK = """  char *own p{i} = malloc(8); if (!p{i}) exit(1); p{i}[0] = 0;
  const char *ref(_) r{i} = p{i};
  if (x > {i}) t += len(r{i}); else t += 1;
  free(p{i});
"""

MODULE = """struct sb{i} {{ char *own data; size_t len, cap; }};
static struct sb{i} *own sb{i}_new(void) {{
  struct sb{i} *own sb = malloc(sizeof *sb);
  if (!sb) exit(1);
  sb->cap = 16; sb->len = 0;
  sb->data = malloc(sb->cap);
  if (!sb->data) exit(1);
  sb->data[0] = '\\0';
  return sb;
}}
static void sb{i}_reserve(struct sb{i} *mut(_) sb, size_t extra) {{
  if (sb->len + extra < sb->cap) return;
  size_t cap = sb->cap;
  while (cap <= sb->len + extra) cap *= 2;
  char *own data = realloc(sb->data, cap);
  if (!data) exit(1);
  sb->data = data;
  sb->cap = cap;
}}
static void sb{i}_append(struct sb{i} *mut(_) sb, const char *ref(_) s) {{
  size_t n = strlen(s);
  sb{i}_reserve(sb, n);
  memcpy(sb->data + sb->len, s, n + 1);
  sb->len += n;
}}
lifetimes(a) static const char *ref(a) sb{i}_view(const struct sb{i} *ref(a) sb) {{ return sb->data; }}
static char *own sb{i}_finish(struct sb{i} *own sb) {{
  char *own s = sb->data;
  free(sb);
  return s;
}}
static void sb{i}_free(struct sb{i} *own sb) {{ free(sb->data); free(sb); }}
static size_t use{i}(void) {{
  struct sb{i} *own sb = sb{i}_new();
  sb{i}_append(sb, "hello");
  size_t n = len(sb{i}_view(sb));
  struct sb{i} *own tmp = sb{i}_new();
  sb{i}_free(tmp);
  char *own s = sb{i}_finish(sb);
  n += len(s);
  free(s);
  return n;
}}
"""


def main():
    kind, n = sys.argv[1], int(sys.argv[2])
    out = [PRE]
    if kind == "many":
        for i in range(n):
            out.append(MODULE.format(i=i))
        out.append("int main(void) { size_t t = 0;\n")
        out.append("".join(f"  t += use{i}();\n" for i in range(min(n, 1))))
        out.append("  return (int)t; }\n")
    else:
        out.append("int f(int x) {\n  size_t t = 0;\n")
        if kind == "straight":
            out += [BLOCK.format(i=i) for i in range(n)]
        elif kind == "loop":
            out.append("  for (int k = 0; k < x; k++) {\n")
            out += [BLOCK.format(i=i) for i in range(n)]
            out.append("  }\n")
        elif kind == "wide":
            for i in range(n):
                out.append(f"  char *own p{i} = malloc(8); if (!p{i}) exit(1); p{i}[0] = 0;\n")
            for i in range(n):
                out.append(f"  if (x > {i}) t += len(p{i});\n")
            for i in range(n):
                out.append(f"  free(p{i});\n")
        elif kind == "switch":
            out.append("  switch (x) {\n")
            for i in range(n):
                out.append(f"  case {i}: {{\n" + BLOCK.format(i=i) + "  } break;\n")
            out.append("  default: break;\n  }\n")
        else:
            sys.exit("unknown kind " + kind)
        out.append("  return (int)t;\n}\nint main(void) { return f(3); }\n")
    sys.stdout.write("".join(out))


if __name__ == "__main__":
    main()
