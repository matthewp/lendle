#!/bin/sh
# Build lendle.wasm, a WASI (wasm32-wasip1) program, against the libraries
# tools/wasm/build-llvm.sh made.
#
#   tools/wasm/build.sh WASI_SDK LLVM_WASM LIBC_INCLUDE OUT.wasm [VERSION]
#
# LIBC_INCLUDE is musl's include directory for x86_64 (Debian and Ubuntu's
# musl-dev has it in /usr/include/x86_64-linux-musl). Its headers and
# Clang's go inside the wasm (tools/wasm/embed.py), so lendle.wasm needs
# nothing else at run time. With wasm-opt on PATH (Binaryen), the result
# is optimized with it too (WASM_OPT=0 skips that).
set -eu

WASI_SDK=$1
LLVM=$2
LIBC=$3
OUT=$4
VERSION=${5:-dev}
LLVM_VERSION=$(cat "$LLVM/VERSION")
BUILD=${BUILD:-build-wasm}
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
mkdir -p "$BUILD"

CC="$WASI_SDK/bin/clang --target=wasm32-wasip1"
CXX="$WASI_SDK/bin/clang++ --target=wasm32-wasip1"
# -DNDEBUG as in the native Release builds: LLVM's headers have asserts
OPT=${OPT:--O2}
OPT="$OPT -DNDEBUG"

python3 "$here/embed.py" "$LLVM/clang-include" "$LIBC" "$BUILD"

objs=""
for f in "$root"/core/*.c; do
  o=$BUILD/$(basename "$f" .c).o
  $CC $OPT -std=c17 -I"$root/include" -Wall -Wextra -Wno-unknown-pragmas \
    -Wno-unused-function -c "$f" -o "$o"
  objs="$objs $o"
done
$CC $OPT -std=c23 -c "$BUILD/headers.c" -o "$BUILD/headers.o"
objs="$objs $BUILD/headers.o"
for f in "$root"/tool/*.cpp; do
  o=$BUILD/$(basename "$f" .cpp).o
  $CXX $OPT -std=c++17 -fno-rtti -fno-exceptions \
    -D_WASI_EMULATED_MMAN -D_WASI_EMULATED_SIGNAL -D_WASI_EMULATED_PROCESS_CLOCKS -D_WASI_EMULATED_GETPID \
    -I"$root/include" -isystem "$LLVM/include" -Wall -Wno-unused-parameter \
    -DLENDLE_VERSION="\"$VERSION\"" -DLENDLE_LLVM_VERSION="\"$LLVM_VERSION\"" \
    -c "$f" -o "$o"
  objs="$objs $o"
done

# Clang's parser recurses deeply: give it an 8 MB stack (placed first, so
# an overflow traps instead of running into the heap), and let memory grow
# to the 4 GB wasm32 allows.
# shellcheck disable=SC2086
$CXX $OPT -o "$BUILD/lendle.wasm" $objs "$LLVM"/lib/*.a \
  -lwasi-emulated-mman -lwasi-emulated-signal -lwasi-emulated-process-clocks -lwasi-emulated-getpid \
  -Wl,-z,stack-size=8388608 -Wl,--stack-first -Wl,--max-memory=4294967296 -Wl,--strip-all

if [ "${WASM_OPT:-1}" != 0 ] && command -v wasm-opt > /dev/null; then
  wasm-opt -O2 --strip-debug --enable-bulk-memory --enable-sign-ext --enable-nontrapping-float-to-int \
    --enable-mutable-globals "$BUILD/lendle.wasm" -o "$OUT"
else
  cp "$BUILD/lendle.wasm" "$OUT"
fi
ls -l "$BUILD/lendle.wasm" "$OUT"
