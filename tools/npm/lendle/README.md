# lendle

*Lendle* (say "LEN-dul") is a borrow checker for C. `lendle` checks C code
against Rust-style ownership and borrowing rules: owned pointers that move,
shared and exclusive borrows, lifetimes and arena regions. The annotations
are macros from one header, `lendle.h`, that expand to nothing in a normal
build, so annotated code still compiles with any C compiler.

Website, guide and playground: https://lendle.cgull.org

```sh
npm i -D @matthewp/lendle
npx lendle src/main.c src/parse.c -- -Iinclude -DNDEBUG
```

Give `lendle` the files to check, then `--` and the flags you compile them
with. It exits 0 when the code passes, 1 when it finds errors and 2 for a
usage error. `npx lendle --help` lists the options.

`lendle.h` is in this package, in `node_modules/@matthewp/lendle/include`: add
`-Inode_modules/@matthewp/lendle/include` after `--`, or copy the header into your
project.

```c
#include <stdlib.h>
#include <lendle.h>

void take(char *own p) { free(p); }

int main(void) {
  char *p = malloc(4);
  take(p);
  free(p);   // error: use of moved value 'p'
  return 0;
}
```

## How it runs

npm installs the native build for your system as an optional dependency:
`lendle-linux-x64-gnu` and `lendle-linux-arm64-gnu` (glibc 2.35 or newer),
`lendle-darwin-arm64` (macOS 14 or newer, with the command line tools for
the system headers) or `lendle-freebsd-x64` (with `pkg install llvm20`).
Everywhere else (Windows, Alpine and other musl systems, older glibc,
Intel Macs) it runs the WebAssembly build, `lendle-wasm32-wasi`, in Node
22 or newer. That build carries its own C library headers and checks code
as x86_64 Linux code; it sees the current directory and lendle.h's, and
any others you list in `LENDLE_WASM_DIRS`. It is slower to start.

- `LENDLE_WASM=1` runs the WebAssembly build even where there's a native one.
- `LENDLE_BINARY=/path/to/lendle` runs that lendle instead.

lendle is also in Homebrew, apt, dnf, the AUR and FreeBSD pkg: see
[Installing](https://lendle.cgull.org/guide#installing).

BSD 3-Clause License.
