#!/bin/sh
# Check an installed lendle (from a package or Homebrew): it runs from
# PATH, finds Clang's headers and lendle.h, passes a clean file and
# reports a planted double free.
#
#   tools/pkg/check.sh [VERSION]
#
# With VERSION, `lendle --version` must print just that, and the manual
# page must be installed next to the binary's prefix (share/man/man1), and
# found by man(1) if there is one. (Packages from before 0.1.5 had no
# manual, so without VERSION it isn't looked for.)
set -eu

lendle --version
if [ $# -gt 0 ]; then
  [ "$(lendle --version)" = "$1" ] || { echo "expected version $1"; exit 1; }
  prefix=$(cd "$(dirname "$(command -v lendle)")/.." && pwd)
  page=
  for f in "$prefix/share/man/man1/lendle.1.gz" "$prefix/share/man/man1/lendle.1"; do
    [ -f "$f" ] && page=$f
  done
  if [ -n "$page" ]; then
    echo "manual: $page"
  elif grep -Eqs '^path-exclude[= ] */usr/share/man/' /etc/dpkg/dpkg.cfg.d/*; then
    echo "manual: not installed, this system's dpkg leaves out /usr/share/man"
  else
    echo "no lendle.1 in $prefix/share/man/man1"; exit 1
  fi
  if [ -n "$page" ] && command -v man >/dev/null; then
    man -w lendle
    man lendle | grep -q 'check C for ownership and borrowing errors' || { echo "man lendle doesn't show the manual"; exit 1; }
  fi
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
