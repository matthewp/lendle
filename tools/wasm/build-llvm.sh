#!/bin/sh
# Cross-build the Clang and LLVM libraries lendle links for wasm32-wasip1.
#
#   tools/wasm/build-llvm.sh WASI_SDK DEST
#
# This is the slow part of the WebAssembly build (most of an hour on four
# cores, and several GB of memory: CI does it and caches DEST). Writes
#
#   DEST/include         LLVM's and Clang's headers, generated ones too
#   DEST/lib/*.a         the static libraries, built for wasm32-wasip1
#   DEST/clang-include   Clang's resource headers (stddef.h, ...)
#
# LLVM can't be built for a WASI host without a patch yet: the upstream
# change is llvm/llvm-project#92677, still open, and
# tools/wasm/llvm-20.1.8-wasi.patch is that change for LLVM 20.1.8 as kept
# by YoWASP (github.com/YoWASP/llvm-project, branch llvmorg-20.1.8+wasm);
# llvm-20.1.8-wasi-rlimit.patch is what wasi-sdk 33's headers need on top.
# The recipe follows YoWASP's clang build: native TableGen first, then the
# libraries with wasi-sdk's clang, no threads, wasi-libc's emulations of
# mmap, signals, process clocks and getpid (none of which lendle uses).
set -eu

WASI_SDK=$1
DEST=$2
VERSION=${LLVM_VERSION:-20.1.8}
JOBS=${JOBS:-$(nproc 2>/dev/null || echo 2)}
here=$(cd "$(dirname "$0")" && pwd)
work=${WORK:-build-wasm-llvm}
mkdir -p "$work" "$DEST"
work=$(cd "$work" && pwd)
DEST=$(cd "$DEST" && pwd)

# The source: only llvm/, clang/ and what they share
src=$work/llvm-project-$VERSION.src
if [ ! -f "$src/.patched" ]; then
  tarball=$work/llvm-project-$VERSION.src.tar.xz
  [ -f "$tarball" ] || curl -fsSL --retry 3 -o "$tarball" \
    "https://github.com/llvm/llvm-project/releases/download/llvmorg-$VERSION/llvm-project-$VERSION.src.tar.xz"
  rm -rf "$src"
  tar -C "$work" -xJf "$tarball" "llvm-project-$VERSION.src/llvm" "llvm-project-$VERSION.src/clang" \
    "llvm-project-$VERSION.src/cmake" "llvm-project-$VERSION.src/third-party"
  for p in "$here/llvm-$VERSION-wasi.patch" "$here/llvm-$VERSION-wasi-rlimit.patch"; do
    (cd "$src" && patch -p1 < "$p")
  done
  touch "$src/.patched"
fi

common="-G Ninja -DCMAKE_BUILD_TYPE=Release
  -DLLVM_ENABLE_PROJECTS=clang -DLLVM_TARGETS_TO_BUILD=WebAssembly
  -DLLVM_INCLUDE_TESTS=OFF -DLLVM_INCLUDE_BENCHMARKS=OFF -DLLVM_INCLUDE_EXAMPLES=OFF
  -DLLVM_INCLUDE_DOCS=OFF -DLLVM_INCLUDE_UTILS=OFF -DLLVM_BUILD_TOOLS=OFF
  -DCLANG_INCLUDE_TESTS=OFF -DCLANG_INCLUDE_DOCS=OFF -DCLANG_BUILD_TOOLS=OFF
  -DCLANG_BUILD_EXAMPLES=OFF -DCLANG_ENABLE_ARCMT=OFF -DCLANG_ENABLE_STATIC_ANALYZER=OFF
  -DLLVM_ENABLE_ZLIB=OFF -DLLVM_ENABLE_ZSTD=OFF -DLLVM_ENABLE_LIBXML2=OFF
  -DLLVM_ENABLE_LIBEDIT=OFF -DLLVM_ENABLE_LIBPFM=OFF"
if command -v ccache > /dev/null; then
  common="$common -DCMAKE_C_COMPILER_LAUNCHER=ccache -DCMAKE_CXX_COMPILER_LAUNCHER=ccache"
fi

# 1. TableGen for the machine doing the build
if [ ! -x "$work/native/bin/clang-tblgen" ]; then
  # shellcheck disable=SC2086
  cmake -S "$src/llvm" -B "$work/native" $common
  ninja -C "$work/native" -j"$JOBS" llvm-min-tblgen llvm-tblgen clang-tblgen
fi

# 2. The libraries, for wasm32-wasip1
WASI_EMULATED="-D_WASI_EMULATED_MMAN -D_WASI_EMULATED_SIGNAL -D_WASI_EMULATED_PROCESS_CLOCKS -D_WASI_EMULATED_GETPID"
WASI_EMULATED_LIBS="-lwasi-emulated-mman -lwasi-emulated-signal -lwasi-emulated-process-clocks -lwasi-emulated-getpid"
# shellcheck disable=SC2086
cmake -S "$src/llvm" -B "$work/wasm" $common \
  -DCMAKE_TOOLCHAIN_FILE="$WASI_SDK/share/cmake/wasi-sdk-p1.cmake" \
  -DWASI_SDK_PREFIX="$WASI_SDK" \
  -DCMAKE_C_FLAGS="$WASI_EMULATED" -DCMAKE_CXX_FLAGS="$WASI_EMULATED" \
  -DCMAKE_EXE_LINKER_FLAGS="$WASI_EMULATED_LIBS" \
  -DLLVM_NATIVE_TOOL_DIR="$work/native/bin" \
  -DLLVM_HOST_TRIPLE=wasm32-unknown-wasip1 \
  -DLLVM_DEFAULT_TARGET_TRIPLE=x86_64-unknown-linux-musl \
  -DLLVM_ENABLE_THREADS=OFF -DLLVM_ENABLE_PIC=OFF -DBUILD_SHARED_LIBS=OFF \
  -DLLVM_ENABLE_ASSERTIONS=OFF -DLLVM_ENABLE_BACKTRACES=OFF -DLLVM_ENABLE_CRASH_OVERRIDES=OFF \
  -DLLVM_ENABLE_UNWIND_TABLES=OFF -DLLVM_ENABLE_PLUGINS=OFF -DLLVM_ENABLE_RTTI=OFF \
  -DLLVM_ENABLE_EH=OFF
# what lendle links (CMakeLists.txt); ninja builds what they need with them
libs="clangTooling clangFrontend clangDriver clangSerialization clangParse clangSema
  clangAnalysis clangASTMatchers clangAST clangEdit clangLex clangBasic"
# shellcheck disable=SC2086
ninja -C "$work/wasm" -j"$JOBS" $libs

# 3. Install by hand: the install target would build everything
rm -rf "$DEST/include" "$DEST/lib" "$DEST/clang-include"
mkdir -p "$DEST/include" "$DEST/lib" "$DEST/clang-include"
for d in "$src/llvm/include" "$work/wasm/include" "$src/clang/include" "$work/wasm/tools/clang/include"; do
  cp -R "$d/." "$DEST/include/"
done
find "$DEST/include" \( -name '*.td' -o -name 'CMakeLists.txt' -o -name '*.cmake' -o -name '*.in' \) -delete
cp "$work/wasm/lib/"*.a "$DEST/lib/"
cp "$src/clang/lib/Headers/"*.h "$DEST/clang-include/"
echo "$VERSION" > "$DEST/VERSION"
ls "$DEST/lib"
du -sh "$DEST"
