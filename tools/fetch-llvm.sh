#!/bin/sh
# Download the official LLVM release and unpack what building lendle needs.
#
#   tools/fetch-llvm.sh VERSION ASSET DEST
#   tools/fetch-llvm.sh 20.1.8 LLVM-20.1.8-Linux-X64 /opt/llvm
#
# The whole release is about 11 GB unpacked, most of it tools lendle doesn't
# use. This keeps the headers, the static Clang/LLVM libraries, libc++,
# Clang's resource headers and the compiler, and leaves empty stand-ins for
# the other files LLVM's CMake package insists exist.
set -eu

VERSION=$1
ASSET=$2
DEST=$3

url="https://github.com/llvm/llvm-project/releases/download/llvmorg-$VERSION/$ASSET.tar.xz"
tmp=${TMPDIR:-/tmp}/$ASSET.tar.xz
[ -f "$tmp" ] || curl -fsSL --retry 3 -o "$tmp" "$url"

mkdir -p "$DEST"
skip="--exclude=*/bin/* --exclude=*/lib/clang/*/lib/* --exclude=*.so --exclude=*.so.* \
  --exclude=*.dylib --exclude=*/lib/libMLIR* --exclude=*/lib/libmlir* \
  --exclude=*/lib/libflang* --exclude=*/lib/libFortran* --exclude=*/lib/liblldb* \
  --exclude=*/lib/libLLVM.* --exclude=*/share/*"
# shellcheck disable=SC2086
tar -xJf "$tmp" -C "$DEST" --strip-components=1 $skip
tools="$ASSET/bin/clang $ASSET/bin/clang++ $ASSET/bin/clang-${VERSION%%.*} $ASSET/bin/lld $ASSET/bin/ld.lld"
# shellcheck disable=SC2086
tar -xJf "$tmp" -C "$DEST" --strip-components=1 $tools

# LLVM's and Clang's CMake exports check that every file they name exists.
for f in "$DEST"/lib/cmake/llvm/LLVMExports-*.cmake "$DEST"/lib/cmake/clang/ClangTargets-*.cmake; do
  grep -o '${_IMPORT_PREFIX}/[^" ]*' "$f" | sed "s|\${_IMPORT_PREFIX}|$DEST|" | sort -u |
  while read -r p; do
    [ -e "$p" ] || { mkdir -p "$(dirname "$p")"; : > "$p"; }
  done
done
"$DEST/bin/clang" --version | head -1
