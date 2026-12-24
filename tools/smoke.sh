#!/bin/sh
# Check an unpacked release archive: the binary runs, finds Clang's headers,
# catches a planted bug, and links nothing from an LLVM install; the
# manual page is there.
#
#   tools/smoke.sh dist/lendle-linux-amd64
set -eu

dir=$1
lendle=$dir/bin/lendle

"$lendle" --version
"$lendle" --version | grep -Eqx '([0-9]+\.[0-9]+\.[0-9]+.*|dev.*)' || { echo "--version should print only the version"; exit 1; }
[ -f "$dir/share/man/man1/lendle.1" ] || { echo "no share/man/man1/lendle.1"; exit 1; }
case "$(uname -s)" in Darwin) otool -L "$lendle" ;; *) ldd "$lendle" ;; esac

case "$(uname -s)" in
  Darwin) deps=$(otool -L "$lendle" | tail -n +2 | grep -v -e '/usr/lib/' -e '/System/' || true) ;;
  FreeBSD) deps=$(ldd "$lendle" | grep /usr/local || true) ;;
  *)      deps=$(ldd "$lendle" | grep -i -e 'clang' -e 'llvm' -e 'c++' || true) ;;
esac
if [ -n "$deps" ] && [ "${ALLOW_LLVM_DEPS:-0}" != 1 ]; then
  echo "unexpected libraries:"; echo "$deps"; exit 1
fi
if [ "$(uname -s)" = Linux ] && command -v readelf >/dev/null &&
   readelf -d "$lendle" | grep -E '\((RPATH|RUNPATH)\)'; then
  echo "the binary shouldn't have a library search path built in"; exit 1
fi

tmp=$(mktemp -d)
cat > "$tmp/moved.c" <<'EOF'
#include <stddef.h>
#include <stdlib.h>
#include "lendle.h"

void take(char *own p) { free(p); }

int main(void) {
  char *p = malloc(4);
  take(p);
  take(p);
  return 0;
}
EOF
cat > "$tmp/ok.c" <<'EOF'
#include <stdlib.h>
#include "lendle.h"

void take(char *own p) { free(p); }

int main(void) {
  char *p = malloc(4);
  take(p);
  return 0;
}
EOF

"$lendle" "$tmp/ok.c" -- -I"$dir/include"
if "$lendle" "$tmp/moved.c" -- -I"$dir/include" > "$tmp/out" 2>&1; then
  echo "lendle missed the use after move"; cat "$tmp/out"; exit 1
fi
grep -q "use of moved value 'p'" "$tmp/out" || { cat "$tmp/out"; exit 1; }
rm -rf "$tmp"
echo "smoke test passed"
