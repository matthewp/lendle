#!/bin/sh
# Check an installed lendle (from a package or Homebrew): it runs from
# PATH, finds Clang's headers and lendle.h, passes a clean file and
# reports a planted double free.
#
#   tools/pkg/check.sh [VERSION]
#
# With VERSION, `lendle --version` must report it.
set -eu

lendle --version
if [ $# -gt 0 ]; then
  lendle --version | grep -q "^lendle $1 " || { echo "expected version $1"; exit 1; }
fi

tmp=$(mktemp -d)
cat > "$tmp/ok.c" <<'C'
#include <stddef.h>
#include <stdlib.h>
#include <lendle.h>

void take(char *own p) { free(p); }

int main(void) {
  char *p = malloc(4);
  take(p);
  return 0;
}
C
cat > "$tmp/twice.c" <<'C'
#include <stdlib.h>

int main(void) {
  char *p = malloc(4);
  free(p);
  free(p);
  return 0;
}
C

lendle "$tmp/ok.c" -- ${LENDLE_INCLUDE:+-I"$LENDLE_INCLUDE"}
if lendle "$tmp/twice.c" > "$tmp/out" 2>&1; then
  echo "lendle missed the double free"; cat "$tmp/out"; exit 1
fi
cat "$tmp/out"
grep -q "double free of 'p'" "$tmp/out" || exit 1
rm -rf "$tmp"
echo "package check passed"
