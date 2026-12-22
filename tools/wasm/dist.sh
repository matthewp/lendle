#!/bin/sh
# Build the WebAssembly release archive of lendle.
#
#   tools/wasm/dist.sh WASI_SDK LLVM_WASM LIBC_INCLUDE VERSION
#
# (see tools/wasm/build.sh for the arguments). Writes
# dist/lendle-wasm32-wasi.tar.gz, which unpacks to lendle-wasm32-wasi/:
#
#   lendle.wasm         lendle as a WASI program, C library and Clang
#                       headers inside
#   lendle-wasm         runs it with wasmtime (or Node)
#   lendle-wasm.mjs     runs it with Node's WASI
#   include/lendle.h    the annotations header, for your project
#   README.md, LICENSE
set -eu

here=$(cd "$(dirname "$0")" && pwd)
NAME=lendle-wasm32-wasi
out=dist/$NAME
rm -rf "$out" "$out.tar.gz"
mkdir -p "$out/include"
"$here/build.sh" "$1" "$2" "$3" "$out/lendle.wasm" "$4"
cp "$here/lendle-wasm" "$here/lendle-wasm.mjs" "$out/"
chmod +x "$out/lendle-wasm"
cp include/lendle.h "$out/include/"
cp README.md LICENSE "$out/"
tar -C dist -czf "$out.tar.gz" "$NAME"
ls -l "$out/lendle.wasm" "$out.tar.gz"
echo "gzipped lendle.wasm: $(gzip -9c "$out/lendle.wasm" | wc -c) bytes"
