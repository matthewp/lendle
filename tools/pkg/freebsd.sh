#!/bin/sh
# Build the FreeBSD package (.pkg) of a FreeBSD release archive. Run it on
# the FreeBSD version the package is for (pkg records the system's ABI).
#
#   tools/pkg/freebsd.sh VERSION ARCHIVE OUTDIR
#
# Writes OUTDIR/lendle-VERSION-freebsd<major>-<arch>.pkg. The package
# holds bin/lendle, include/lendle.h, the manual page and the docs under
# /usr/local, and
# depends on llvm20, whose libraries and Clang headers the binary uses (the
# version recorded is the installed one). A VERSION that isn't a release
# number (dev-1a2b3c4) becomes 0.0.0.dev.1a2b3c4: pkg versions can't hold
# a hyphen.
set -eu

version=$1 archive=$2 out=$3
case $version in [0-9]*) ;; *) version=0.0.0.$version ;; esac
version=$(echo "$version" | tr - .)
major=$(uname -r | cut -d. -f1)
arch=$(uname -m)
llvm=$(pkg query %v llvm20)
[ -n "$llvm" ] || { echo "llvm20 isn't installed" >&2; exit 1; }

mkdir -p "$out"
out=$(cd "$out" && pwd)
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
tar -C "$work" -xzf "$archive"
src=$(echo "$work"/lendle-freebsd-*)

stage=$work/stage
install -d "$stage/usr/local/bin" "$stage/usr/local/include" "$stage/usr/local/share/doc/lendle" \
  "$stage/usr/local/share/man/man1"
install -m 755 "$src/bin/lendle" "$stage/usr/local/bin/lendle"
install -m 644 "$src/include/lendle.h" "$stage/usr/local/include/lendle.h"
install -m 644 "$src/README.md" "$src/LICENSE" "$stage/usr/local/share/doc/lendle/"
gzip -9n < "$src/share/man/man1/lendle.1" > "$stage/usr/local/share/man/man1/lendle.1.gz"
chmod 644 "$stage/usr/local/share/man/man1/lendle.1.gz"

cat > "$work/plist" <<'PLIST'
bin/lendle
include/lendle.h
share/man/man1/lendle.1.gz
share/doc/lendle/README.md
share/doc/lendle/LICENSE
PLIST

cat > "$work/manifest" <<UCL
name: lendle
version: "$version"
origin: devel/lendle
comment: "Borrow checker for C"
desc: <<EOD
Lendle checks ownership and borrowing annotations in C code: use after
free, double free, leaks and conflicting borrows, before the code runs.

WWW: https://lendle.cgull.org
EOD
www: "https://lendle.cgull.org"
maintainer: "matthew@matthewphillips.info"
prefix: "/usr/local"
categories: [devel]
licenselogic: "single"
licenses: [BSD3CLAUSE]
deps: {
  llvm20: { origin: "devel/llvm20", version: "$llvm" }
}
UCL

pkg create -M "$work/manifest" -p "$work/plist" -r "$stage" -o "$work"
mv "$work/lendle-$version.pkg" "$out/lendle-$version-freebsd$major-$arch.pkg"
pkg info -F "$out/lendle-$version-freebsd$major-$arch.pkg"
pkg info -l -F "$out/lendle-$version-freebsd$major-$arch.pkg"
