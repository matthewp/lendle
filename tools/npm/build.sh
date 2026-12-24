#!/bin/sh
# Lay out lendle's npm packages from a release's archives and pack them.
#
#   tools/npm/build.sh VERSION ASSETS_DIR OUTDIR
#
# ASSETS_DIR holds the release's lendle-*.tar.gz (linux-amd64, linux-arm64,
# macos-arm64, freebsd-amd64, wasm32-wasi). Writes each package's directory
# to OUTDIR/pkg/<name> and its tarball (npm pack) to OUTDIR/<name>-VERSION.tgz
# (@matthewp/lendle's: pkg/lendle and matthewp-lendle-VERSION.tgz):
#
#   @matthewp/lendle        the command: bin/lendle.js (tools/npm/lendle),
#                           include/lendle.h; optionalDependencies on all
#                           of the others, at exactly VERSION
#   lendle-linux-x64-gnu    bin/lendle and lib/clang (Clang's headers), as
#   lendle-linux-arm64-gnu  in the archive, so lendle finds them next to
#   lendle-darwin-arm64     itself; os/cpu (and libc) say where it installs
#   lendle-freebsd-x64
#   lendle-wasm32-wasi      lendle.wasm and its Node runner; installs
#                           everywhere, the fallback
#
# The runner is tools/wasm/lendle-wasm.mjs from this checkout (the same
# file the wasm archive carries, perhaps newer). Platform packages go to
# npm first, @matthewp/lendle last: OUTDIR/ORDER lists the tarballs in that order.
set -eu

[ $# -eq 3 ] || { echo "usage: $0 VERSION ASSETS_DIR OUTDIR" >&2; exit 2; }
version=$1
assets=$(cd "$2" && pwd)
mkdir -p "$3"
out=$(cd "$3" && pwd)
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
echo "$version" | grep -Eqx '[0-9]+\.[0-9]+\.[0-9]+(-[0-9A-Za-z.-]+)?' ||
  { echo "not a version: $version" >&2; exit 2; }

repo=matthewp/lendle
common() { # description
  cat <<JSON
  "version": "$version",
  "description": "$1",
  "license": "BSD-3-Clause",
  "homepage": "https://lendle.cgull.org",
  "repository": {
    "type": "git",
    "url": "git+https://github.com/$repo.git"
  },
  "bugs": {
    "url": "https://github.com/$repo/issues"
  },
JSON
}

readme() { # name what
  cat <<EOF
# $1

$2 of [lendle](https://www.npmjs.com/package/@matthewp/lendle), the
borrow checker for C. Install \`@matthewp/lendle\` rather than this: it
depends on this package and runs it.

\`\`\`sh
npm i -D @matthewp/lendle
npx lendle file.c
\`\`\`

https://lendle.cgull.org
EOF
}

rm -rf "$out/pkg"
rm -f "$out"/lendle*-"$version".tgz "$out/matthewp-lendle-$version.tgz" "$out/ORDER"
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

# name archive os cpu libc what
native() {
  name=$1 archive=$2
  dir=$out/pkg/$name
  tar -C "$tmp" -xzf "$assets/$archive.tar.gz"
  mkdir -p "$dir/bin"
  cp "$tmp/$archive/bin/lendle" "$dir/bin/"
  chmod 755 "$dir/bin/lendle"
  cp -R "$tmp/$archive/lib" "$dir/"
  cp "$tmp/$archive/LICENSE" "$dir/"
  readme "$name" "$6" > "$dir/README.md"
  libc=
  [ -n "$5" ] && libc="
  \"libc\": [\"$5\"],"
  {
    echo "{"
    echo "  \"name\": \"$name\","
    common "$6 of lendle, the borrow checker for C"
    cat <<JSON
  "os": ["$3"],
  "cpu": ["$4"],$libc
  "preferUnplugged": true
}
JSON
  } > "$dir/package.json"
}

native lendle-linux-x64-gnu lendle-linux-amd64 linux x64 glibc "The Linux x64 (glibc) build"
native lendle-linux-arm64-gnu lendle-linux-arm64 linux arm64 glibc "The Linux arm64 (glibc) build"
native lendle-darwin-arm64 lendle-macos-arm64 darwin arm64 "" "The macOS arm64 build"
native lendle-freebsd-x64 lendle-freebsd-amd64 freebsd x64 "" "The FreeBSD x64 build"

# the WebAssembly build: no os or cpu, so it installs everywhere
name=lendle-wasm32-wasi
dir=$out/pkg/$name
tar -C "$tmp" -xzf "$assets/$name.tar.gz"
mkdir -p "$dir"
cp "$tmp/$name/lendle.wasm" "$tmp/$name/LICENSE" "$dir/"
cp "$root/tools/wasm/lendle-wasm.mjs" "$dir/"
readme "$name" "The WebAssembly (WASI) build, for Node 22 or newer," > "$dir/README.md"
{
  echo "{"
  echo "  \"name\": \"$name\","
  common "The WebAssembly build of lendle, the borrow checker for C"
  cat <<JSON
  "engines": {
    "node": ">=22"
  },
  "preferUnplugged": true
}
JSON
} > "$dir/package.json"

# the command
dir=$out/pkg/lendle
mkdir -p "$dir/bin" "$dir/include"
cp "$here/lendle/bin/lendle.js" "$dir/bin/"
chmod 755 "$dir/bin/lendle.js"
cp "$here/lendle/README.md" "$dir/"
cp "$tmp/$name/include/lendle.h" "$dir/include/"
cp "$tmp/$name/LICENSE" "$dir/"
deps=
for p in lendle-linux-x64-gnu lendle-linux-arm64-gnu lendle-darwin-arm64 lendle-freebsd-x64 lendle-wasm32-wasi; do
  deps="$deps${deps:+,
}    \"$p\": \"$version\""
done
{
  echo "{"
  echo "  \"name\": \"@matthewp/lendle\","
  common "A borrow checker for C: Rust-style ownership and borrowing rules, checked by Clang"
  cat <<JSON
  "keywords": ["c", "borrow-checker", "ownership", "lifetimes", "static-analysis", "clang", "linter"],
  "bin": {
    "lendle": "bin/lendle.js"
  },
  "engines": {
    "node": ">=22"
  },
  "optionalDependencies": {
$deps
  },
  "preferUnplugged": true
}
JSON
} > "$dir/package.json"

for p in lendle-linux-x64-gnu lendle-linux-arm64-gnu lendle-darwin-arm64 lendle-freebsd-x64 lendle-wasm32-wasi lendle; do
  node -e 'JSON.parse(require("fs").readFileSync(process.argv[1], "utf8"))' "$out/pkg/$p/package.json"
  (cd "$out/pkg/$p" && npm pack --ignore-scripts --silent --pack-destination "$out" > /dev/null)
  t=$p-$version.tgz
  [ "$p" = lendle ] && t=matthewp-$t # npm pack names @scope/name scope-name-VERSION.tgz
  [ -f "$out/$t" ] || { echo "npm pack didn't write $t" >&2; exit 1; }
  echo "$t" >> "$out/ORDER"
done
cd "$out"
while read -r t; do
  printf '%-36s %6s KB packed, %6s KB unpacked, %s files\n' "$t" \
    "$(( $(wc -c < "$t") / 1024 ))" \
    "$(( $(tar -xzOf "$t" | wc -c) / 1024 ))" \
    "$(tar -tzf "$t" | wc -l)"
done < ORDER
