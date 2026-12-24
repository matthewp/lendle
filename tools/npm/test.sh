#!/bin/sh
# Install lendle (@matthewp/lendle) from npm into a new project and check it: --version,
# --help, exit statuses, a clean file with lendle.h, a planted double free.
#
#   tools/npm/test.sh VERSION [TARBALL_DIR]
#
# With TARBALL_DIR (tools/npm/build.sh's OUTDIR), installs from a local
# registry serving those tarballs (tools/npm/registry.mjs), so the optional
# dependencies resolve as they will from npmjs.com; without, from
# npmjs.com itself. Run from the repository's root. Environment:
#
#   NPM_CLIENT=npm|pnpm|yarn   what installs it (yarn = Yarn 2+ with Plug'n'Play)
#   EXPECT=native|wasm         which build must run
#   EXPECT_STDERR=text         what lendle --version must say on stderr
#   OUT=dir                    also write lendle's output (and exit status)
#                              on the demos to dir, to compare builds
#
# Nothing touches your own npm, pnpm or Yarn configuration or caches.
set -eu

[ $# -ge 1 ] || { echo "usage: $0 VERSION [TARBALL_DIR]" >&2; exit 2; }
version=$1
client=${NPM_CLIENT:-npm}
pkg=@matthewp/lendle # the command; its platform packages are unscoped
root=$(pwd)
[ -f "$root/tools/npm/registry.mjs" ] || { echo "run this from the repository's root" >&2; exit 2; }
[ -z "${OUT:-}" ] || { mkdir -p "$OUT" && OUT=$(cd "$OUT" && pwd); }
tmp=$(mktemp -d)
pid=
cleanup() { [ -z "$pid" ] || kill "$pid" 2>/dev/null || true; rm -rf "$tmp"; }
trap cleanup EXIT
fail() { echo "FAIL: $*" >&2; exit 1; }

registry=https://registry.npmjs.org/
if [ $# -ge 2 ]; then
  node "$root/tools/npm/registry.mjs" "$2" > "$tmp/registry.out" 2> "$tmp/registry.log" &
  pid=$!
  for _ in $(seq 1 100); do
    grep -q '^registry ' "$tmp/registry.out" 2>/dev/null && break
    sleep 0.1
  done
  registry=$(sed -n 's/^registry //p' "$tmp/registry.out")
  [ -n "$registry" ] || { cat "$tmp/registry.log"; fail "the local registry didn't start"; }
fi

# a project of its own, with its own configuration and caches
proj=$tmp/project
mkdir -p "$proj"
cd "$proj"
echo '{ "name": "lendle-npm-test", "version": "1.0.0", "private": true }' > package.json
export npm_config_userconfig="$tmp/npmrc" npm_config_cache="$tmp/npm-cache"
export npm_config_registry="$registry" npm_config_update_notifier=false
# npx's notices ("npm notice run ...", on stderr) aren't lendle's output
export npm_config_loglevel=warn
printf 'registry=%s\n' "$registry" > "$tmp/npmrc"
echo "== installing $pkg@$version with $client from $registry"
case $client in
  npm)
    npm install --save-dev --no-audit --no-fund "$pkg@$version"
    run() { npx --no-install lendle "$@"; }
    nodex() { node "$@"; } ;;
  pnpm)
    pnpm add --save-dev --store-dir "$tmp/pnpm-store" "$pkg@$version"
    run() { pnpm exec lendle "$@"; }
    nodex() { node "$@"; } ;;
  yarn)
    host=$(echo "$registry" | sed -E 's|^https?://([^:/]+).*|\1|')
    cat > .yarnrc.yml <<EOF
npmRegistryServer: "${registry%/}"
unsafeHttpWhitelist: ["$host"]
nodeLinker: pnp
enableGlobalCache: false
enableTelemetry: false
# Yarn holds back versions younger than a day by default; these are new
npmMinimalAgeGate: 0
EOF
    touch yarn.lock
    yarn --version
    yarn add --dev "$pkg@$version"
    [ -f .pnp.cjs ] || fail "yarn didn't use Plug'n'Play"
    run() { yarn lendle "$@"; }
    nodex() { yarn node "$@"; } ;;
  *) fail "NPM_CLIENT must be npm, pnpm or yarn" ;;
esac
[ $# -lt 2 ] || { echo "served:"; sed 's/^/  /' "$tmp/registry.log"; }

inc=$(nodex -p 'require("path").join(require("path").dirname(require.resolve("@matthewp/lendle/package.json")), "include")')
echo "lendle.h is in $inc"

# --version, --help
v=$(run --version)
echo "--version: $v"
[ "$v" = "$version" ] || fail "--version printed '$v', not $version"
if [ -n "${EXPECT_STDERR:-}" ]; then
  err=$(run --version 2>&1 > /dev/null)
  echo "stderr: $err"
  case $err in *"$EXPECT_STDERR"*) ;; *) fail "stderr doesn't say '$EXPECT_STDERR'" ;; esac
fi
run --help > "$tmp/help" || fail "--help exited $?"
last=$(tail -n 1 "$tmp/help")
echo "--help: $last"
case $last in
  "lendle $version, built with LLVM "*" for wasm32-wasi") build=wasm ;;
  "lendle $version, built with LLVM "*) build=native ;;
  *) fail "--help's last line is '$last'" ;;
esac
echo "this is the $build build"
[ -z "${EXPECT:-}" ] || [ "$build" = "$EXPECT" ] || fail "expected the $EXPECT build, got $build"

# exit statuses
status() { set +e; run "$@" > "$tmp/out" 2>&1; s=$?; set -e; }
status
[ "$s" = 2 ] || fail "no arguments exited $s, not 2"
status -x file.c
[ "$s" = 2 ] || fail "an unknown option exited $s, not 2"
grep -q "unknown option '-x'" "$tmp/out" || { cat "$tmp/out"; fail "no usage error for -x"; }

cat > ok.c <<'C'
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
cat > twice.c <<'C'
#include <stdlib.h>

int main(void) {
  char *p = malloc(4);
  free(p);
  free(p);
  return 0;
}
C
status ok.c -- -I"$inc"
[ "$s" = 0 ] || { cat "$tmp/out"; fail "ok.c exited $s"; }
# a path relative to the project, and an absolute one, as written
if [ "$client" != yarn ]; then
  status ok.c -- -Inode_modules/@matthewp/lendle/include
  [ "$s" = 0 ] || { cat "$tmp/out"; fail "ok.c with -Inode_modules/@matthewp/lendle/include exited $s"; }
fi
abs=$(nodex -p 'require("path").resolve("ok.c")')
status "$abs" -- -I"$inc"
[ "$s" = 0 ] || { cat "$tmp/out"; fail "$abs exited $s"; }
status twice.c
cat "$tmp/out"
[ "$s" = 1 ] || fail "twice.c exited $s, not 1"
grep -q "double free of 'p'" "$tmp/out" || fail "lendle missed the double free"

# the demos, clean and with each bug, for comparing builds byte for byte
if [ -n "${OUT:-}" ]; then
  mkdir -p ex/include
  cp "$root/include/lendle.h" ex/include/
  for c in "$root"/demos/*/*.c; do cp "$c" ex/; done
  for c in ex/*.c; do
    n=$(basename "$c" .c)
    { set +e; run "$c" -- -Iex/include; echo "exit $?"; set -e; } > "$OUT/$n.txt" 2>&1
  done
  for b in $(grep -o 'BUG_[A-Z_]*' "$root/demos/wc/wc.c" | sort -u); do
    { set +e; run ex/wc.c -- -Iex/include -D"$b"; echo "exit $?"; set -e; } > "$OUT/wc-$b.txt" 2>&1
  done
  # diagnostics name files by absolute path: make them relative again
  g=$(node -p 'let p = process.cwd().replace(/\\/g, "/"); /^[A-Za-z]:\//.test(p) ? "/" + p[0].toLowerCase() + p.slice(2) : p')
  for f in "$OUT"/*.txt; do
    sed -e "s|$g/||g" -e "s|$(pwd -P)/||g" -e "s|$(pwd)/||g" "$f" > "$f.tmp" && mv "$f.tmp" "$f"
  done
  echo "outputs in $OUT"
fi
echo "npm package check passed: $client, $build build, lendle $version"
