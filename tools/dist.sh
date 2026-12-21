#!/bin/sh
# Build a self-contained release archive of lendle.
#
#   tools/dist.sh LLVM_DIR VERSION NAME
#
# LLVM_DIR is an LLVM/Clang 20 install with static libraries (the official
# release tarball, see tools/fetch-llvm.sh). Writes dist/NAME.tar.gz, which
# unpacks to NAME/:
#
#   bin/lendle              statically linked against Clang, LLVM (and libc++
#                           on Linux)
#   lib/clang/<N>/include   Clang's own headers (stddef.h, stdarg.h, ...);
#                           lendle finds them next to itself
#   include/lendle.h        the annotations header, for your project
#   README.md, LICENSE
set -eu

LLVM_DIR=$1
VERSION=$2
NAME=$3
BUILD=${BUILD:-build-release}

case "$(uname -s)" in
  Darwin)
    CC=${CC:-clang} CXX=${CXX:-clang++}
    EXTRA="-DCMAKE_OSX_DEPLOYMENT_TARGET=${MACOSX_DEPLOYMENT_TARGET:-14.0}"
    ;;
  FreeBSD)
    CC=${CC:-$LLVM_DIR/bin/clang} CXX=${CXX:-$LLVM_DIR/bin/clang++}
    EXTRA=""
    ;;
  *)
    CC=${CC:-$LLVM_DIR/bin/clang} CXX=${CXX:-$LLVM_DIR/bin/clang++}
    EXTRA="-DCMAKE_EXE_LINKER_FLAGS=-fuse-ld=lld"
    ;;
esac

cmake -S . -B "$BUILD" -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_C_COMPILER="$CC" -DCMAKE_CXX_COMPILER="$CXX" \
  -DLLVM_DIR="$LLVM_DIR/lib/cmake/llvm" -DClang_DIR="$LLVM_DIR/lib/cmake/clang" \
  -DLENDLE_STATIC="${LENDLE_STATIC:-ON}" -DLENDLE_VERSION="$VERSION" $EXTRA
cmake --build "$BUILD" -j"${JOBS:-2}"

major=$("$BUILD/lendle" --version | sed 's/.*(LLVM \([0-9]*\).*/\1/')
out=dist/$NAME
rm -rf "$out" "$out.tar.gz"
mkdir -p "$out/bin" "$out/lib/clang/$major" "$out/include"
cp "$BUILD/lendle" "$out/bin/"
strip "$out/bin/lendle"
cp -R "$LLVM_DIR/lib/clang/$major/include" "$out/lib/clang/$major/"
cp include/lendle.h "$out/include/"
cp README.md LICENSE "$out/"
tar -C dist -czf "$out.tar.gz" "$NAME"
echo "wrote $out.tar.gz"
