#!/bin/sh
# Check an unpacked lendle-wasm32-wasi archive: it runs under wasmtime and
# (if there is a Node 22 or later) Node, finds its headers, sees relative
# and absolute paths, and catches a planted use after move.
#
#   tools/wasm/smoke.sh dist/lendle-wasm32-wasi
set -eu

dir=$(cd "$1" && pwd)
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
mkdir -p "$tmp/src/inc"
cp "$dir/include/lendle.h" "$tmp/src/inc/"
cat > "$tmp/src/moved.c" <<'C'
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

void take(char *own p) { free(p); }

int main(void) {
  char *p = strdup("x");
  take(p);
  printf("%s\n", p);
  return 0;
}
C
cat > "$tmp/src/ok.c" <<'C'
#include <stdlib.h>
#include <stdint.h>
#include <stdarg.h>
#include <unistd.h>
#include <pthread.h>
#include <sys/socket.h>
#include "lendle.h"

void take(char *own p) { free(p); }

int main(void) {
  char *p = malloc(4);
  take(p);
  return 0;
}
C

runtimes=wasmtime
if command -v node > /dev/null 2>&1 &&
   [ "$(node -p 'process.versions.node.split(".")[0]')" -ge 22 ]; then
  runtimes="$runtimes node"
fi
for rt in $runtimes; do
  echo "== $rt"
  export LENDLE_WASM_RUNTIME=$rt
  "$dir/lendle-wasm" --version
  "$dir/lendle-wasm" --version | grep -Eqx '([0-9]+\.[0-9]+\.[0-9]+.*|dev.*)'
  "$dir/lendle-wasm" --help | tail -1 | grep -q 'for wasm32-wasi$'
  (cd "$tmp/src" && "$dir/lendle-wasm" ok.c -- -Iinc)
  (cd "$tmp" && "$dir/lendle-wasm" "$tmp/src/ok.c" -- -I"$tmp/src/inc")
  if (cd "$tmp/src" && "$dir/lendle-wasm" moved.c -- -Iinc) > "$tmp/out" 2>&1; then
    echo "lendle missed the use after move"; cat "$tmp/out"; exit 1
  fi
  cat "$tmp/out"
  grep -q "^$tmp/src/moved.c:12:18: error: use of moved value 'p'" "$tmp/out" || { echo "unexpected output"; exit 1; }
done
echo "smoke test passed"
