# Lendle: a borrow checker for C

*Lendle* (say "LEN-dul") is the project; `lendle` is the binary.
Website and guide: https://lendle.cgull.org. Downloads:
[releases](https://github.com/matthewp/lendle/releases).

`lendle` checks C code against Rust-style ownership and borrowing rules:
owned pointers that move, shared (`ref`) and exclusive (`mut`) borrows with
non-lexical lifetimes, lifetime parameters on functions and structs, and
arena *regions*. Checking is on by default for every file. Plain,
unannotated C gets Rust-like defaults (a `const T *` parameter is a shared
borrow, a `T *` parameter a mutable one, `malloc`'s result is owned), and
annotations say the rest. Code opts out with `unsafe`. Bounds are checked
too: indexing and pointer arithmetic are allowed where the index is
plainly in range (a constant, or a counting loop over a fixed-size
array) and otherwise go through *slice types*, structs that pair a
pointer with its length (`--no-bounds` or `#pragma lendle no_bounds`
turns that off). The annotations are macros from
[`include/lendle.h`](include/lendle.h). In a normal build they expand to
nothing, so annotated code compiles with any C compiler, to identical
machine code. Under the checker they turn into clang attributes that
`lendle` reads.

It is a standalone Clang libTooling program (like clang-tidy), and it comes
with six small, real CLI programs that use it. Each has a correct version
that passes the checker, builds with gcc and clang, and runs, plus bug
variants that the checker must flag.

```
$ lendle demos/wc/wc.c -- -Iinclude -DBUG_MUTATE_WHILE_BORROWED
demos/wc/wc.c:124:10: error: cannot borrow '*buf' as mutable because it is also borrowed as shared
  124 |   upcase(buf);
      |          ^
demos/wc/wc.c:117:32: note: borrow of '*buf' created here
  117 |   const char *w = longest_word(buf, &wlen);
      |                                ^
demos/wc/wc.c:126:59: note: borrow later used here
  126 |   printf("longest word: %.*s (%zu letters)\n", (int)wlen, w, wlen);
      |                                                           ^
```

## Installing

With [Homebrew](https://brew.sh), on macOS 14 or newer (Apple silicon) or
Linux:

```sh
brew install matthewp/cgull/lendle
```

On Debian 12 or newer and Ubuntu 22.04 or newer (amd64 and arm64), add
the cgull package repository once and install from it; `apt upgrade` then
keeps lendle up to date:

```sh
sudo install -d -m 0755 /etc/apt/keyrings
sudo curl -fsSLo /etc/apt/keyrings/cgull.gpg https://pkg.cgull.org/cgull.gpg
sudo curl -fsSLo /etc/apt/sources.list.d/cgull.sources https://pkg.cgull.org/cgull.sources
sudo apt update
sudo apt install lendle
```

On Fedora (x86_64 and aarch64), the same with dnf, which asks you to accept
the key the first time:

```sh
sudo curl -fsSLo /etc/yum.repos.d/cgull.repo https://pkg.cgull.org/cgull.repo
sudo dnf install lendle
```

On FreeBSD 14 or 15 (amd64), as root; `pkg` installs `llvm20` from
FreeBSD's own repository, and `pkg upgrade` keeps lendle up to date:

```sh
mkdir -p /usr/local/etc/pkg/repos /usr/local/etc/pkg/keys
fetch -o /usr/local/etc/pkg/keys/cgull.pub https://pkg.cgull.org/freebsd/cgull.pub
fetch -o /usr/local/etc/pkg/repos/cgull.conf https://pkg.cgull.org/freebsd/cgull.conf
pkg update
pkg install lendle
```

On Arch Linux (x86_64 and aarch64), install
[`lendle-bin`](https://aur.archlinux.org/packages/lendle-bin) from the AUR
with any AUR helper, or build it yourself with makepkg:

```sh
yay -S lendle-bin
```

```sh
git clone https://aur.archlinux.org/lendle-bin.git
cd lendle-bin
makepkg -si
```

With npm, in a project (pnpm and Yarn work too):

```sh
npm i -D @matthewp/lendle
npx lendle file.c -- -Inode_modules/@matthewp/lendle/include
```

npm installs the native build for Linux (x64 and arm64, glibc 2.35 or
newer), macOS (Apple silicon) or FreeBSD (with `pkg install llvm20`).
Machines without a native build (Windows, Alpine and other musl systems,
older glibc, Intel Macs) use the WebAssembly build, which needs Node 22 or
newer and is slower to start. `lendle.h` is in
`node_modules/@matthewp/lendle/include`.

The apt and dnf repositories are signed with the OpenPGP key `0D5A 88B5
EEA9 AC16 4F71 CD82 3A52 87F2 AD59 D82C` (cgull packages), and the FreeBSD
one with an RSA key; both keys, and the files these commands fetch, are in
[matthewp/cgull-packages](https://github.com/matthewp/cgull-packages).

To install one package by hand instead, download it from the latest
release (`lendle_arm64.deb` and `lendle.aarch64.rpm` for arm64); install a
newer one the same way to upgrade:

```sh
curl -LO https://github.com/matthewp/lendle/releases/latest/download/lendle_amd64.deb
sudo apt install ./lendle_amd64.deb
sudo dnf install https://github.com/matthewp/lendle/releases/latest/download/lendle.x86_64.rpm
```

The packages put `lendle` on your `PATH` and `lendle.h` in `/usr/include`.
On FreeBSD it's in `/usr/local/include` and with Homebrew in
`$(brew --prefix)/include`, which compilers don't search by themselves:
pass `-I/usr/local/include` (or `-I$(brew --prefix)/include`) after `--`,
or copy the header into your project. They need glibc 2.35 or newer on
Linux, and your system's C library headers (the packages pull in
`libc6-dev` or `glibc-devel`; Xcode's command line tools on macOS). For
other systems there are archives for Linux, macOS and FreeBSD and a
WebAssembly build on the [releases
page](https://github.com/matthewp/lendle/releases) (see Release builds
below), or build from source.

## Building and running

It needs an LLVM/Clang 20 release with headers and `libclang-cpp`. homelab2
has the official LLVM 20.1.8 Linux release in `~/.local/opt/llvm-20.1.8`.
That release's `libclang-cpp.so` is built against libc++, so the tool is
compiled with the release's own `clang++ -stdlib=libc++ -fno-rtti` (the
Makefile and CMakeLists handle that).

```sh
make            # cmake configure + build -> build/lendle
make test       # unit tests + all demos (about 4 s)

build/lendle file.c [more.c ...] [-- -Iinclude -DFOO ...]
```

Each file is parsed as C23 (`-std=c23 -D__LENDLE__`). Every file named on
the command line is checked, and so is every header it includes that isn't
a system header (clang's `isInSystemHeader`: the `<...>` headers in the
system directories, `-isystem` paths, and anything with `#pragma clang
system_header`). System headers are trusted, not checked. Errors use the normal clang format, with notes pointing at the
borrow or move involved. A file that doesn't compile gets only its compile
errors; the borrow checker skips it. The exit status is 0 without errors
(warnings don't count), 1 with errors, and 2 for a usage error (an unknown
option before `--`, or no files).
Every error is reported: lendle passes `-ferror-limit=0` (a later
`-ferror-limit=N` among the flags still wins), and two errors at one place
are both reported when they name different variables (two leaks at one
`}`).
`--debug` dumps the dataflow state per CFG block, `--profile` prints where
the time went, and `--dump-ir` prints the IR the front end hands to the
checker core (see "How it works") instead of checking. `--no-bounds`
turns bounds checking off in every file except those with `#pragma
lendle bounds` (see "Bounds and slice types"); `#pragma lendle
no_bounds` turns it off for one file. `--bounds` is accepted and does
nothing, since bounds are checked by default. `-DNAME` and `-IDIR`
may also come before `--`. `lendle --help` summarizes the options;
`lendle --version` prints just the version number (`0.1.5`, or `dev` for a
build that wasn't given one).

The manual page, `man/lendle.1`, is made from the site's
`site/src/pages/lendle.1.html` by `tools/man.py`: edit the HTML and run
it. `make test` checks that the two match and that the manual lists the
options `--help` does. Release archives carry it as
`share/man/man1/lendle.1`, and every package installs it.

### Release builds

Pushing a version tag builds lendle for Linux (x86_64, arm64), macOS
(arm64) and FreeBSD (x86_64), and as WebAssembly (below), packages the
Linux builds as `.deb` and `.rpm`, and publishes a GitHub Release
(`.github/workflows/release.yaml`):

```sh
git tag v0.1.0 && git push origin v0.1.0    # a tag with a hyphen is a pre-release
```

The packages are built with [nfpm](https://nfpm.goreleaser.com) from the
Linux archives (`tools/pkg/nfpm.yaml`, `tools/pkg/packages.sh`), and each is
installed and checked (`tools/pkg/check.sh`) in Ubuntu 22.04 and 24.04,
Debian 12 and Fedora before the release. They install the archive's
`bin/` and `lib/` together in `/usr/lib/lendle`, with `/usr/bin/lendle` a
symlink, so lendle finds Clang's headers next to itself. Each release has
them under their versioned names (`lendle_0.1.3-1_amd64.deb`,
`lendle-0.1.3-1.x86_64.rpm`) and as `lendle_amd64.deb`, `lendle_arm64.deb`,
`lendle.x86_64.rpm` and `lendle.aarch64.rpm`, which `releases/latest/download/`
always finds.

After a release (not a pre-release), the workflow writes the Homebrew
formula from `tools/pkg/lendle.rb.in` and the release's `SHA256SUMS`
(`tools/pkg/formula.sh`), pushes it to the tap,
[matthewp/homebrew-cgull](https://github.com/matthewp/homebrew-cgull), and
then installs and tests it with Homebrew on macOS and Linux.

The FreeBSD build runs on FreeBSD 14.4 and 15.1 (the releases FreeBSD's
own packages are built for), and each makes a `.pkg`
for its major version (`tools/pkg/freebsd.sh`: `/usr/local/bin/lendle`,
`/usr/local/include/lendle.h`, depending on `llvm20`), attached as
`lendle-<version>-freebsd14-amd64.pkg` and `-freebsd15-amd64.pkg`.
After a release, the `pkg-publish` job commits the new tag to
`projects/lendle` in
[matthewp/cgull-packages](https://github.com/matthewp/cgull-packages)
(with the deploy key in the `release` environment's
`CGULL_PACKAGES_DEPLOY_KEY`), whose workflow then rebuilds and uploads the
apt, dnf and FreeBSD repositories at pkg.cgull.org from the release's
packages. `pkg-check` waits, for up to an hour, until every repository's
signed index lists the new version, and fails the run if one doesn't;
then `pkg-install` and `pkg-install-freebsd` install it from the
repositories as Installing says (`tools/pkg/repo-install.sh`) in Ubuntu
22.04 and 24.04, Debian 12 and Fedora on x86_64 and arm64, and on FreeBSD
14.4 and 15.1, and check it.

After a release, the workflow also updates the Arch Linux package
[`lendle-bin`](https://aur.archlinux.org/packages/lendle-bin) in the AUR
(`.github/workflows/aur.yaml`): in an Arch Linux container it writes the
PKGBUILD from `tools/pkg/aur/PKGBUILD.in` and the release's `SHA256SUMS`
and the `.SRCINFO` (`tools/pkg/aur/render.sh`), builds, installs and checks
the package (`tools/pkg/aur/install.sh`), and pushes both files to the
AUR with the SSH key in the `release` environment's `AUR_SSH_KEY`. Then
`aur-check` installs `lendle-bin` from the AUR in a fresh Arch Linux as a
normal user and checks that it's the new version. The package installs
the same files as the `.deb`.

Then the `npm` job (`.github/workflows/npm.yaml`) makes the npm packages
from the release's archives (`tools/npm/build.sh`): `@matthewp/lendle`, the command
(`tools/npm/lendle/bin/lendle.js`), and its optional dependencies
`lendle-linux-x64-gnu`, `lendle-linux-arm64-gnu`, `lendle-darwin-arm64`,
`lendle-freebsd-x64` and `lendle-wasm32-wasi`, all at the same version. The
command runs the native build if there's one for the system, and
otherwise the WebAssembly build in Node. The job installs the tarballs from
a local registry (`tools/npm/test.sh`, `tools/npm/registry.mjs`) on Linux
x64 and arm64, macOS, Windows, Alpine and FreeBSD, and with pnpm and Yarn,
and checks them; then it publishes them to npm, platform packages first,
with trusted publishing (no token: each package's trusted publisher names
`release.yaml`, the calling workflow, with no environment), waits for
npm to serve them and installs them from npm on fresh runners. Publishing
only happens while the repository variable `NPM_TRUSTED` is `true`;
versions already on npm are skipped. The first release on npm was
published by hand with `tools/npm/publish-first.sh`, which also prints the
commands that add the trusted publishers.

Once the release is up, set `PLAY_VERSION` in `site/src/main.c` to the new
version and push: the site's playground (`/playground`) runs that release's
`lendle-wasm32-wasi` build, which the site fetches when it is built (see
`site/README.md`).

Each archive, `lendle-<os>-<arch>.tar.gz` (checksums in `SHA256SUMS`), holds
`bin/lendle`, Clang's own headers in `lib/clang/20/include` (lendle finds
them next to itself), `include/lendle.h`, the manual page in
`share/man/man1/lendle.1`, this README and the license.
Unpack it anywhere and put `bin` on your `PATH`. Linux and macOS builds link
Clang and LLVM statically (and libc++ on Linux), so nothing else is needed
but your system's C library headers (`libc6-dev` or similar; Xcode's command
line tools on macOS 14 or newer, where lendle asks `xcrun` for the SDK
unless `SDKROOT` or `-isysroot` says); the Linux build needs glibc 2.35 or
newer. The FreeBSD build links the `llvm20` package's libraries, so it needs
`pkg install llvm20`. `lendle --version` prints the version; the last line
of `lendle --help` names the LLVM it was built with.

The same build works by hand: `tools/fetch-llvm.sh 20.1.8
LLVM-20.1.8-Linux-X64 /opt/llvm` fetches the parts of the LLVM release it
needs, `tools/dist.sh /opt/llvm 0.1.0 lendle-linux-amd64` builds
`dist/lendle-linux-amd64.tar.gz` (`-DLENDLE_STATIC=ON`; it needs zlib and
zstd development files), and `tools/smoke.sh dist/lendle-linux-amd64`
checks it. Running the workflow by hand (Actions, "Run workflow") builds,
packages and tests every platform without releasing, installs the
formula the tap has now, installs what pkg.cgull.org serves now, and
builds the AUR package from the run's Linux archive and installs what the
AUR has now, without pushing anything. The AUR workflow can also be run by
hand for a release tag, which builds and checks its package without
publishing it, and the npm workflow for a release (the latest by
default), which packs, installs and checks the npm packages without
publishing them.

### WebAssembly build

`lendle-wasm32-wasi.tar.gz` is lendle as a WASI program (wasm32-wasip1): one
`lendle.wasm` that runs anywhere [wasmtime](https://wasmtime.dev) or
Node 22 or newer does. Unpack it and run the wrapper, which uses wasmtime
if it's on your `PATH` and Node otherwise:

```sh
lendle-wasm32-wasi/lendle-wasm file.c -- -Iinclude
LENDLE_WASM_RUNTIME=node lendle-wasm32-wasi/lendle-wasm file.c -- -Iinclude

# or without the wrapper
wasmtime run --dir . lendle-wasm32-wasi/lendle.wasm file.c -- -Iinclude
```

It gives the same diagnostics as the native builds and needs no C headers
installed: `lendle.wasm` carries musl's C library headers and Clang's own,
and checks code as x86_64 Linux code would be compiled (as with
`--target=x86_64-linux-musl`; a `--target` or `--sysroot` among the flags
changes that). Under strict `-std=c23`, which lendle uses, those
headers declare what C23 adds (`strdup`, `strndup`, `memccpy`, `gmtime_r`,
`localtime_r`, `timegm`), as glibc's do.

A wasm program sees only the directories it is given. `lendle-wasm` gives
it the current directory, under its real path, so relative and absolute
paths both work; list any others (for `-I` paths outside it) in
`LENDLE_WASM_DIRS`, separated by colons. With plain `wasmtime --dir .`,
paths are relative to `.`, diagnostics name files as `/file.c`, and every
run takes a few seconds to start (wasmtime's own cache is slow to load).

The first time it runs, `lendle-wasm` has wasmtime compile `lendle.wasm`
to machine code (a minute or so, and about 1 GB of memory) and keeps the
result next to it as `lendle.cwasm` (or in `~/.cache/lendle`); after that
it starts in a tenth of a second and checks small files as fast as the
native build, big ones up to about twice as slowly. Under Node there is no
such cache: every run pays a second or more to start. Extra wasmtime flags
go in `LENDLE_WASMTIME_FLAGS`.

Building it: Clang and LLVM can't be built for a WASI host without a patch
yet (llvm/llvm-project#92677); `tools/wasm/llvm-20.1.8-wasi.patch` is that
change for LLVM 20.1.8. `tools/wasm/build-llvm.sh WASI_SDK DEST` cross-builds
the Clang libraries lendle links with wasi-sdk 33
(`tools/wasm/get-wasi-sdk.sh`), without threads; it takes most of an hour on
four cores, so CI caches the result. `tools/wasm/dist.sh WASI_SDK DEST
/usr/include/x86_64-linux-musl VERSION` (musl's headers from Debian's or
Ubuntu's `musl-dev`) builds `dist/lendle-wasm32-wasi.tar.gz`, running
`wasm-opt` if it's on the `PATH`, and `tools/wasm/smoke.sh` checks it. The
`wasm` job of the release workflow (`.github/workflows/wasm.yaml`) does all
of this, runs the test suite under wasmtime, and compares its output with the
native Linux build's on every test file (`tools/wasm/difftest.py`).

## The annotations

| Write | Means |
|---|---|
| `char *own p` | `p` owns what it points to. Assigning or passing it **moves** it. It must be freed or moved before its scope ends. |
| `const char *ref(a) s` | shared borrow with lifetime `a` (any number at once, read-only) |
| `char *mut(a) s` | exclusive borrow with lifetime `a` (no other access while it's alive) |
| `ref(_)` / `mut(_)` | anonymous lifetime (elided) |
| `ref(static)` | lives forever (string literals, globals) |
| `char *ref(bk) p` / `mut(bk)` | borrows from what parameter `bk` points to, also when `bk` is `own` (a cursor into a buffer the call takes and gives back: it dies when the buffer is moved, freed or reallocated) |
| `char *ref(return) *uninit newp` | an out-parameter whose cursor borrows from the result (`bk = bk_insert(bk, p, &newp)`); `struct LT(s, return) *uninit v` for a struct |
| `char *ref(bk, return) *p` | an in/out cursor: in, it borrows from `bk` (own); out, from the result |
| `struct sb *uninit b` | a mutable borrow of memory not set up yet: the function must fill in every owned field before returning (an init function; Rust's `&mut MaybeUninit<T>`) |
| `struct sb *drop b` | a mutable borrow of a struct the caller owns, whose owned fields the function releases: it must free, move out or null every one before returning, and afterwards the caller's fields are moved out (a destructor; Rust's `drop_in_place`) |
| `char *own *uninit out` | an out-only owned out-parameter: the function sets `*out` on every path (unless `out` is null) without reading it; the caller's pointer needn't hold anything first |
| `const char *ref(a) *out` | an out-parameter that hands back a borrow (Rust's `out: &mut &'a T`): the function may store only what lives for `a` in `*out`, and afterwards the caller's pointer borrows what was passed under `a`, on top of what it held. `*uninit` makes it out-only: set on every path, the old value is gone |
| `struct sb *clear b` | a reset function's parameter: it frees (or moves out) every owned field and leaves it NULL, so the struct stays valid and empty and the caller can keep using it (`curlx_dyn_free`, a `take` that hands the buffer over; Rust's `Vec::clear` / `mem::take`) |
| `ok_if(K) int f(...)` / `ok_unless(K)` | before a function: it succeeds when its result is (isn't) `K`. A pointer result means success when it is non-NULL without saying so; a `bool` result is normalised (`true` = ok) |
| `T *own on_ok p`, `T *own *uninit on_ok out`, `T *clear on_err p` | after a parameter's other annotations: its effect (`own`: taken; an out-parameter: written; `drop`/`clear`: released; `uninit`: filled) happens only when the call succeeds (`on_ok`) or fails (`on_err`); otherwise the argument is as it was. Rust's `Result<T, E>`: failure gives you nothing, or gives the value back |
| `alloc_like` / `zalloc_like` / `realloc_like` / `dealloc_like` | before a function: it behaves like `malloc` / `calloc` / `realloc` / `free` (named after Rust's `GlobalAlloc`), whatever else it takes (`__FILE__`, `__LINE__`, a context) |
| `ref(region)` / `mut(region)` | belongs to the innermost open region (see below); a `ref(region)` field, or a parameter the function keeps, takes only region memory (or `'static`), never a local. `region` is an implicit lifetime of every function: region memory read out of a parameter's struct belongs to it |
| `lifetimes(a, b) T f(...)` | declares the lifetime names a function uses |
| `struct lifetimes(a) iter { const int *ref(a) cur; };` | a struct with a lifetime parameter |
| `struct LT(iter, a) it` | a struct type with its lifetime argument(s) |
| `region_mark size_t arena_mark(...)` | calling it opens a region; the result names it |
| `region_release void arena_release(..., size_t m)` | closes region `m` and all regions opened after it |
| `struct node *raw prev` | a raw pointer: no ownership and no loan (Rust's `*mut T`). Storing or copying one is always allowed; reading through one, or making an owner or a borrow of one, needs `unsafe` (back links, list tails, iterators) |
| `unsafe { ... }` | no diagnostics inside this block (its effects are still tracked) |
| `struct buf { char *ptr; size_t len; } slice(ptr, len);` | a slice type: `ptr` points to `len` elements. Only the type's own functions may index or offset `ptr`, or set either field, so the length its getters check against stays true (see "Bounds and slice types") |
| `slice_impl(buf) char buf_get(...)` | before a function: it is one of `buf`'s own functions, trusted to index and offset like `unsafe` code, and to set `buf`'s fields. Names one or more slice types |
| `unsafe stmt;` | permits raw pointer use (`[raw-deref]`), untracked places (`[untracked-*]`), indexing and pointer arithmetic (`[bounds]`, `[slice-field]`) and a pointer a library may keep (`[may-keep]`) in one statement; other errors there are still reported. A declaration it makes stays in scope (`unsafe struct node *mut(_) n = r;` turns a raw pointer into a checked borrow) |
| `unsafe T f(...) { ... }` | the body of `f` isn't checked; its signature is trusted as written |
| `#pragma lendle unsafe(file)` | this file isn't checked; its declarations are trusted as written |
| `#pragma lendle borrows <zlib.h>` | the functions declared in that header (found as `#include` finds it; with no argument, in this file) only borrow the pointers they are given, `...` included: none keeps one after the call (see "Libraries") |

Unannotated pointers take defaults (next section), so most parameters and
locals need nothing. Annotations are needed where the defaults can't say
it: `own` on a struct field, parameter or result that holds or transfers
ownership; named lifetimes when a result borrows from one of several
inputs, or a struct holds a borrow; `ref(static)`; regions.

Type annotations go **right after the `*` they qualify**: `char *own p`,
`void *mut(r) f(...)`. Clang rejects `own char *p`. A lifetime list goes
before a function declaration or between `struct` and the tag. The macros
take their names: code that includes `lendle.h` can't have identifiers
called `own`, `ref`, `mut`, `raw`, `uninit`, `drop`, `clear`, `on_ok`, `on_err`,
`ok_if`, `ok_unless`, `alloc_like`, `zalloc_like`, `realloc_like`,
`dealloc_like`, `unsafe`, `lifetimes`, `LT`, `slice` or `slice_impl` (a library header can wrap
them, as cgull's `CG_REGION` and curl's `CURL_OWN` do). Function
attributes (`ok_if`, `alloc_like`, `slice_impl`, ...) go **in front** of the declaration:
clang rejects an attribute after a function's parameter list. `slice(ptr,
len)` goes after a struct's closing brace (or between `struct` and the
tag).

### Defaults

Checking is on for every file, and an unannotated pointer means this:

| Unannotated | Treated as |
|---|---|
| `const T *` parameter | `ref(_)`: a shared borrow with a fresh lifetime |
| `T *` parameter | `mut(_)`: a mutable borrow with a fresh lifetime |
| returned pointer, exactly one pointer input | a borrow of that input (Rust's elision): shared if it points to `const` or that input is shared, else mutable |
| returned pointer, no pointer input or several | an error asking for an annotation, unless the function is `unsafe` or in a system header |
| local | inferred from its initializer and the values assigned to it (below) |
| `malloc`/`calloc`/`realloc`/`strdup`/... result | `own` |
| struct field | still needs `own`, `ref(a)` or `mut(a)` (an error otherwise) |
| `struct holder`, declared `struct lifetimes(a) holder` | `struct LT(holder, _)` (Rust's elided lifetimes): fresh lifetimes in a signature, inferred in a body; in a struct field, an error asking for `LT(holder, a)` |
| `T **` parameter (`const char **endp`) | the pointer it points to has a fresh lifetime of its own (Rust's `&mut &T`), which counts as one more input for the result's elision: storing a borrow of another parameter in `*endp` needs `lifetimes(a)` on both |
| global | not tracked, so nothing is needed, unless owned memory is moved in and out of it: then `static T *own g;` |

* **Locals.** A local is `own` if it is initialized or assigned from a call
  that returns `own` (`char *p = malloc(n);`, `p = strdup(s);`, `struct sb
  *b = sb_new();` when `sb_new` returns `own`). Otherwise it is a borrow
  whose loans come from what it is given, as for every local: shared if it
  points to `const` or is given a shared borrow (a `ref` variable, field or
  result, a string literal, or a place behind one: `&p[i]`, `&p->f`, `*pp`
  of a `T *ref(a) *pp`), and shared too if nothing writes through it or
  its copies, passes it to a mutable parameter, stores or returns it (a
  read-only cursor, Rust's `&*s`; its address given to a `T *ref(a) *`
  out-parameter, and `*p` given to `printf`, are reads); mutable
  otherwise. Taking ownership from
  another variable or a field (`char *own s = sb->data;`) still says `own`:
  `char *p = buf;` borrows `buf`, it doesn't move it.
* **Results.** The result borrows from its one pointer parameter, like
  `fn f(s: &mut T) -> &mut U` in Rust. A function returning fresh memory
  without `own` on its result gets "'f' returns owned memory, but its
  return type has no 'own' ...; write 'own' after the '*'". With no
  pointer parameter, the error says to write `own` or `ref(static)`.
  `unsafe` functions and system headers skip these errors; their callers
  see a plain pointer that may borrow from every argument.
* **`main`**'s parameters stay unannotated (`argv` isn't borrowed from
  anyone the checker knows about).
* **Trusted declarations** (system headers, `unsafe(file)` files) aren't
  checked, so lendle can't know what they do with a pointer. A call
  borrows its pointer arguments (mutably if the parameter points to
  non-const), and the result may borrow from all of them. A C library
  function is taken to give them back when it returns, unless the
  built-in table says it keeps one (`setvbuf`, `putenv`,
  `pthread_create`'s argument). Any other library's function may keep a
  pointer it is given: it must be an owner (which moves in) or static
  data (see "Libraries"). libc's allocation functions have built-in
  signatures on top of that (see "Rules"). A redeclaration with
  annotations overrides both (see "Redeclarations").

### Redeclarations

A function has one contract, which its calls are checked against and its
body is held to (`docs/core.md`). It is merged from its declarations slot
by slot. The result and each parameter come from the definition if the
definition annotates that slot, else from the first declaration that does
(one outside the system headers before one inside), else from the first
declaration. Each attribute (`ok_if`, `alloc_like`, ...) comes from the
first declaration that writes it. So `char *ref(static) getenv(const char
*name);` after `<stdlib.h>` makes `getenv` return a `'static` borrow. A
function declared plainly first and with annotations later gets the
annotations. A header prototype can carry the annotations for a plain
definition, and the body is checked against them (`h47`); a plain `struct
ent *` parameter's elided lifetime arguments don't count as annotating it
(`r23`). A declaration
that writes a slot or an attribute differently from the contract is an
error.

* **libc.** An annotated redeclaration of a function first declared in a
  system header is the user's signature: it replaces the built-in table
  entry, and its unannotated pointers take the checked defaults (it is the
  user's declaration). What annotations can't say is kept when the
  annotations agree with the table: `free`/`fclose` with an `own` first
  parameter still free (rather than move), `malloc`'s memory is still
  fresh and `calloc`'s zeroed with an `own` result, `realloc` (`own` in and
  out) still keeps what was stored in the block, `getline` with a `T *own *`
  first parameter still fills it. `strchr`'s shared result, `strtol`'s
  and `strtok_r`'s out-parameters, `scanf`'s outputs and `memset`'s zeroing give way to the user's
  signature. An unannotated redeclaration changes nothing, even one that
  comes before the system header (a project header may deprecate `strcpy`
  that way, `r20`).
* **Libraries.** An annotated redeclaration of another library's
  function is the user's claim about it, as for libc: its unannotated
  pointers are borrows that end with the call. A variadic one's `...`
  is still taken to keep what it is given, unless the redeclaration
  has a `format` attribute. stubs/ holds such redeclarations for a few
  common libraries.
* **Headers.** A prototype in another file (a header) whose annotations
  differ from its annotated definition's is an error: other files see only
  the header, and are checked against it, lifetimes of what a `T **`
  parameter points to included. (Forward declarations in the same file
  needn't repeat the annotations.)

### unsafe

`unsafe` is one macro from `lendle.h`. Under the checker it expands to
`_Pragma("lendle unsafe")`, and lendle decides from what follows it what it
marks; in a normal build it is empty, so it costs nothing (`make test`
builds `tests/unit/unsafe_levels.c` with gcc and clang and compares the
machine code with the annotation-free text).

* `unsafe { ... }`: a block. No diagnostics are reported inside, but what
  it does (moves, frees, borrows) still counts afterwards.
* `unsafe` before one statement (`unsafe n->prev->next = n->next;`), in
  a block or as the body of an `if`, `else` or loop: it permits what
  `unsafe` is for, using raw pointers (`[raw-deref]`), places lendle
  can't follow (`[untracked-*]`), indexing and pointer arithmetic
  (`[bounds]`, `[slice-field]`), a pointer a library may keep
  (`[may-keep]`), and an unused result. Any other error
  in the statement (a leak, a double free, a use after move) is still
  reported; to vouch for one, use a block (`unsafe { free(n); }`). A
  declaration stays in scope: `unsafe const struct node *ref(_) t =
  l->tail;` gives a borrow checked from there on. In a macro body,
  `unsafe` covers the statement it starts, in each use of the macro.
* `unsafe` before a function (`unsafe char *pick(char *a, char *b)`, or
  `static unsafe void f(...)`): its body isn't checked, and its signature is
  trusted as written: unannotated parameters take the defaults, but a
  result it can't infer is a plain pointer instead of an error. Callers
  need nothing special and are still checked. Marking any declaration of
  the function counts.
* `#pragma lendle unsafe(file)`: the whole file (a `.c` or a header) isn't
  checked, and its declarations are trusted like a system header's (so
  its functions may keep the pointers they are given, unless the file
  also says `#pragma lendle borrows`). In
  a normal build it is an unknown pragma; compilers ignore it, but
  `-Wall` warns unless `-Wno-unknown-pragmas` is given.

An `unsafe` that is not right before a block, a statement or a function
gets a warning. `unchecked` is the old name of the block form and still
works.

### Libraries

A library's header says nothing lendle can check about what its
functions do with the pointers they are given, and some keep one after
the call: an HTTP client's `curl_easy_setopt` keeps the POST body until
the transfer, and a logger may keep the name it is given. So an
unannotated function declared in a system header (or an `unsafe(file)`
file) that isn't the C library's may keep each pointer it is given, and
what it is given must be an owner, which moves in, or static data:

```c
char *body = strdup(text);
curl_easy_setopt(h, CURLOPT_POSTFIELDS, body);
free(body);  // error: use of moved value 'body'
```

```c
char body[64];
curl_easy_setopt(h, CURLOPT_POSTFIELDS, body);
// error: 'curl_easy_setopt' may keep the pointers passed in its '...',
// but this one points to local variable 'body': ... [may-keep]
```

Not kept, so they need nothing: a pointer to `const` data that holds no
pointers (`const char *`, `const struct point *`) and `const void *`
(read as bytes); a handle, a pointer to a struct the header doesn't
define (`sqlite3 *`, `SSL *`) or to a typedef of `void` (`CURL *`);
function pointers; NULL; and raw pointers. A variadic function without
a `format` attribute keeps what its `...` is given, with the same
exceptions.

To say what a library function does:

* `#pragma lendle borrows <zlib.h>` (or `"mylib.h"`) in the code that
  includes it says no function in that header keeps a pointer, `...`
  included. With no argument, it says so of the file it is in: a
  header of redeclarations starts with it.
* An annotated redeclaration says it of one function: its unannotated
  pointers borrow, `own` moves in, `ref(static)` keeps for good. A
  variadic's `...` stays kept, unless it has a `format` attribute.
* `unsafe` before the statement, for one call.

stubs/ has headers of such redeclarations for curl and zlib (`lendle
app.c -- -include stubs/curl.h`), with ownership too:
`curl_easy_escape` returns an owner, freed with `curl_free`. To free
something a library uses until a later call (`curl_easy_cleanup`), give
it a raw pointer, which lendle doesn't track:

```c
char *raw r = (char *raw)body;  // gives the owner up
unsafe curl_easy_setopt(h, CURLOPT_POSTFIELDS, r);
curl_easy_perform(h);
curl_easy_cleanup(h);
unsafe free(r);
```

### Rules

* **Ownership.** Reading an `own` place into an owned destination (a
  variable, an `own` parameter, a return value) moves it. Afterwards it's an
  error to use it, free it or move it again until it's reassigned. At the end
  of its scope an owned variable must be freed, moved or null. Assigning over
  an owned pointer that still holds something leaks it. Discarding an owned
  call result (`malloc(10);`) is a leak.
* **Owned fields.** `struct node { struct node *own next; }`. Freeing a node
  requires its owned fields to be moved out (or null) first. Moving a node
  requires them to be valid. A field moved out of a struct you only borrow
  (`n = s->head` through `struct stack *mut(_) s`) must be put back before
  you return, like `Option::take` and replace. For a fresh `malloc` the
  fields start uninitialized, so filling them in doesn't count as
  overwriting; freeing it right away is fine, but once a field has been
  stored, freeing the struct leaks it. A call whose result is `void
  *own` and that was given no owner (each `own` parameter got `NULL`, or
  there are none: `xmalloc(n)`, `xrealloc(NULL, n)`) returns fresh memory
  too, since nothing typed can be in a `void *` nobody handed over; in
  exchange a checked function may not return a pointer whose owned fields
  hold values as `void *own`. After a local struct is passed by
  `mut`, its owned fields are still owned and must be freed, unless it is
  passed to a destructor that takes `T *drop p`: the callee frees, moves
  out or nulls every owned field before it returns (checked at each
  return), the fields must hold values (or null) at the call, and
  afterwards they are moved out. Using one, or lending the struct, is then
  an error ("use of moved value", "cannot borrow 'b' while 'b.s' is moved
  out", a second drop included) until it is set up again by assignments or
  an init function, which may refill dropped fields. `calloc`
  memory and a struct cleared with `memset(p, 0, n)` have null owned
  fields (so `goto fail; ... free(p->a)` on a half-built object is fine).
  An init function takes `T *uninit p`: inside, the owned fields start
  uninitialized and must all be set (or null) by every return; at the
  call, the struct must not still hold an owner (that would leak), and
  afterwards its fields are owned. Without `uninit`, `b->data = malloc(n)`
  through a plain `T *` is an overwrite of a pointer the caller owns.
  Moving or freeing an owner also checks what its owned fields point to
  (`free(o->in->data); outer_free(o);` is caught).
* **Struct values.** A struct with owned fields isn't `Copy`: copying,
  passing or returning one by value moves its owned fields (`struct str b
  = a;` leaves `a.p` moved), a struct returned by a call holds values that
  must be freed (or kept: discarding it is a leak), and a by-value
  parameter owns its fields. The owned fields of `struct box b;` start
  uninitialized. Borrowing a struct while one of its owned fields is moved
  out or freed is an error (Rust's "borrow of partially moved value"), and
  freeing or moving a struct checks the owned fields of structs nested in
  it by value too.
* **Owners don't move in place.** `p++` or `p += n` on an owned pointer is
  an error: `free` needs the pointer the allocation returned. Advance a
  borrow (`char *q = p;`) instead.
* **`?:`** moves or borrows both arms: `free(c ? p : q)` moves `p` and `q`
  (a conditional move of either), and `x = c ? p : q` borrows both.
* **Aliases.** A local borrow of a struct or of a pointer (`struct sb *a
  = b;`, `char *own *pp = &p;`) remembers what it points to, so freeing or
  moving through it (`free(a->data)`, `free(*pp)`) acts on the original,
  and a borrow stored through it (`pv = &v; pv->p = tmp;`) is a borrow
  held by `v`. `void *` contexts count too. Only an *exact* alias (one
  known target) carries moves over to the original. When the target
  isn't known exactly (it came from a call, from `c ? &a : &b`, from too
  deep a path), a field moved out through the borrow must be put back
  through it before the borrow is reassigned or goes out of scope, as at
  a function's return; its loan keeps the original from being used
  meanwhile. (Alias paths are cut off at six projections and sets at
  eight targets, so loops like `n = n->next` settle.) A borrow stored
  through a call's result (`h = slot(&r, 0); h->p = tmp;`) is held by
  what the result mutably borrows (`r`).
* **Out-parameters.** A `T *own *` parameter (`getline`'s `lineptr`) is
  in/out: `&p` passed for it must hold a valid owner (or null) and holds
  one afterwards, so the caller must free it. Inside the function, `*out`
  is unknown, so it can be replaced but not leaked. `*out = tmp` with an
  unannotated `*out` can't point at the function's locals. `T *own
  *uninit out` is out only: `&p` may hold nothing (but not an owner, which
  would leak), and inside, `*out` starts uninitialized and must be set (or
  null) on every path where `out` isn't null. Passing `out` itself on to
  another out-parameter fills `*out`.
* **Borrows through out-parameters** (Rust's `out: &mut &'a T`, gap
  `c13`). In `lifetimes(a) void get(const char *ref(a) *out, const char
  *ref(a) src)`, the callee's `*out = x` (also `out[k] = x`, through an
  alias of `out`, or by passing `out` on) needs `x` to live for `a`; a
  `ref(static)` pointee needs `'static`, `ref(region)` region memory. At
  the call, `get(&s, buf)` makes `s` borrow `buf`, *on top of* what it
  held (the callee may not write; a struct field or `p->q` target works
  the same), so `free(buf)` and then using `s` is an error. With `T
  *ref(a) *uninit out` the callee must set `*out` on every path, so the
  old loans are gone (a strong update) and `&s` isn't a use of `s`; with
  `on_ok`/`on_err` too, each outcome keeps its own loans until the status
  is tested (old ones on the other outcome). An unannotated `T **` has an
  elided lifetime of its own, as in Rust: the callee can store only what
  it got through `*out` itself. A `T **` to a struct with lifetime
  parameters (`struct LT(view, a) *own *uninit out`) gives the struct's
  lifetimes to the parameter, and passing a struct the caller can see to
  a callee that may store a borrow in it is checked like a store into it.
  Only one level is followed: in `T *ref(a) *ref(b) *ppp` the outer
  pointer's `b` is the tracked one.
* **Clear.** A `T *clear p` callee must leave every owned field of `*p`
  NULL at each return (freed, moved out, or never set); "freed but not
  set to NULL" is an error, as is moving a field out of `T *own *clear
  pp` without nulling it. At the call the fields must hold values (or
  NULL); afterwards they are NULL, so the caller may use, refill or clear
  the struct again, and a struct reached through a borrowed pointer can
  be cleared and returned (which `drop` forbids: it leaves fields moved).
* **Status-correlated effects.** A call to an `ok_if`/`ok_unless`
  function (or one returning a pointer) with `on_ok`/`on_err` parameters
  has both outcomes until a branch tells them apart: the result tested
  directly (`if (f(&b))`, `if (f(&b) != OK)`, `!`, `__builtin_expect`), in
  a local (`rc = f(&b); if (rc) ...`), in a `switch` (an enum `default`
  that leaves one enumerator is that case, like a Rust `match`), or on the
  right of `&&`/`||` (`if (n && f(&b))`). Until then the argument is
  "taken on one outcome only", so freeing or using it is an error, as is
  leaking it. A status local keeps its meaning across joins: `result =
  add(a); if (!result) result = add(b); ... if (result) return;` (each
  site is decided on the path that ran it), a loop starting from `result
  = OK`, `c ? f(&b) : g(&b)`, and `return result ? 1 : 0`. Writing
  anything else to the local, or taking its address, ends this. Inside
  the callee, each `return` is classified (a constant, NULL, a returned
  owner known NULL, or a callee status forwarded with the same test) and
  only that outcome's effects are checked, so the out-parameter must be
  written on success and left alone (or NULL) on failure; a return whose
  outcome can't be told is checked against both, with a note. A
  non-pointer result with `on_ok`/`on_err` parameters needs `ok_if` or
  `ok_unless`.
  On failure an out-parameter is *as it was or NULL*, never "filled", so
  a caller that ignores the status must start from `= NULL` (Rust:
  `let mut x = None`).
* **Allocator wrappers.** `alloc_like` and friends give a wrapper libc's
  built-in rules (fresh owned memory; zeroed fields; realloc's failure
  path; free consumes even a struct whose fields were dropped), so no
  borrow is created from its other pointer arguments: `curl_dbg_malloc(n,
  __LINE__, __FILE__)` is `malloc`, not a borrow of `__FILE__` (Rust
  doesn't infer lifetimes for allocator results either).
* **Null.** `if (!p)`, `if (p == NULL)`, `if ((p = malloc(n)) == NULL)`,
  `while (p)`, `if (unlikely(!p))` (`__builtin_expect`) and so on are
  understood: on the null branch `p` holds nothing, so returning without
  freeing it is fine. A test of a borrow that was given an owner's value
  exactly (`char *cur = p; if (!cur) return;`) is a test of the owner.
  The facts are path-sensitive at every return, so `if (p) free(p);` at
  the end of a function is fine.
* **Borrows.** Passing or assigning a pointer to a `ref`/`mut` destination
  borrows what it points to (`*buf`). `&x` borrows `x`. A borrow stays alive
  as long as some variable that may hold it is still going to be used: that's
  non-lexical lifetimes. While a shared borrow is alive the place can't be
  written, mutably borrowed, moved or freed. While a mutable borrow is alive
  the place can't be used at all, except through that borrow. Writing through
  a `ref` is an error. A `mut` can't be made from a `ref`. Two arguments of
  one call can't conflict (`sb_append(sb, sb_view(sb))`), including a
  borrow carried inside a struct argument or behind `&s`, and an owner
  moved by one argument can't be used or lent by another (`sink2(p, p)`).
  A borrow an argument holds lives until the call returns, whether it is
  in a variable that dies there or a temporary: `f(sb_view(b), b)` can't
  move `b`, and in `f(sb_view(b), sb_append(b, s))` the later argument
  can't mutate `b` (arguments are taken left to right, as in Rust; C's
  order is unspecified, which is no safer).
  A field or element reached through a call result (`get(x)->f`,
  `&at(v, i)->f`) keeps the borrow the result carries. An owned call
  result used up by an operator (`strdup(s)[0]`, `malloc(n) == NULL`) is a
  leak. Compound literals are locals of their block, so their address
  can't be returned. Borrows of a local
  can't outlive it, either at scope end or by being returned. Data reached
  through a `ref` pointer is frozen, so loans *through* it never conflict
  with each other (`sb_view(b->s)` twice). Assigning a new value to a
  pointer variable is a shallow write: it ends the loans of what the
  variable used to point to, as in Rust's NLL (`p = advance(p)`; a fresh
  borrow per loop iteration).
* **Function signatures.** Calls are checked against signatures only. Loans
  flowing in through parameters with lifetime `a` flow out through an `a`
  result. Elision follows Rust: if there is exactly one input lifetime, an
  `_` output takes it; otherwise you must name it. A function body may only
  return borrows whose lifetime its signature promises.
* **Borrows tied to a parameter or the result.** `ref(p)` / `mut(p)`,
  with `p` a parameter of the same declaration (and no declared lifetime
  of that name), borrows from what `p` points to. With `p` own, the
  borrow lasts while the caller's argument stays put: a call that takes
  the buffer may take its tied cursors with it (`bk = bk_insert(bk, p,
  &p)`), but any other borrow of the buffer, or the old cursor used after
  the call, is an error. `ref(return)` on what an out-parameter points to
  borrows from the result: the caller must assign the result (or return
  it), and the body must leave every such out-parameter pointing into
  the buffer it returns. A shared tie also lets a struct and a field of
  it into one call (`ctx_ref(d, d->x)` with `const char *ref(d) x`); a
  mutable or untied one is still "more than once". Function pointer types
  can't carry the ties. Details and the errors: `docs/core.md`, "Borrows
  tied to a parameter or the result".
* **Raw pointers.** A `T *raw` parameter, local, field or result has no
  ownership and no loan: storing an owner or a borrow in one moves
  nothing and borrows nothing, and a local given one is raw. Reading or
  writing through it, or making an owner or a borrow of it, is an error
  outside `unsafe` (`[raw-deref]`). Memory reached through it has no
  duties; a borrow an unsafe statement makes of one (`unsafe struct node
  *mut(_) n = h->next;`) is checked from there on, as one made of the raw
  value is. A pointer
  to a raw slot (`T *raw *`) and a pointer to an owned or borrowed one
  don't convert into each other outside `unsafe`, and a raw value stays
  raw through an integer (`(T *)(uintptr_t)p`). A cast of an owner to a
  raw type (`(T *raw)it`) gives it up, as `Box::into_raw`. A raw
  parameter lends nothing (so `ref(p)` can't tie to it): `del(l,
  l->head)` is fine and
  the callee may free the node by taking it from the link that owns it.
  In a doubly linked list the forward chain owns and the back links are
  raw (`tests/gaps/r27_doubly_linked_list.c`).
* **Struct lifetimes.** A struct value (or a pointer to one) carries the
  loans stored in its borrowed fields. Passing `&it` to a `mut(b)` parameter
  of type `struct LT(splitter, a) *` gives the callee the `a` loans
  separately from the `b` borrow of `it` itself. That's what lets `fields`
  call `split_next(&it, ...)` in a loop while earlier fields stay alive.
* **Regions.** The dataflow state includes the stack of open regions. A call
  to a `region_mark` function pushes one, and the integer it returns is
  tagged with it. A result with lifetime `region` belongs to the innermost
  open region. With no region open, it lives as long as the arena: the
  arena parameter is also borrowed under the `region` lifetime. A
  `region_release(m)` call is an error if anything allocated in `m` or a
  later region is still going to be used. At a control-flow join the open
  regions must agree (a `continue` between mark and release is caught), and
  none may be open at return. A `ref(region)` field or
  variable, and a `ref(region)` parameter of a function that returns no
  `region` borrow (so the function may keep it), take only region memory,
  `ref(region)` or `'static` borrows passed in, string literals and
  globals; a local is an error, since it may be gone before the region is
  released. The exception is an **arena**: a `ref(region)` borrow of a
  struct that holds no region memory itself (`const struct arena
  *ref(region) a`), which is what region memory is allocated from. Callers
  may pass a local arena; whatever the call allocates from it (a result,
  an out-parameter, a struct it fills) borrows it, and the body may keep
  what it allocates but not the arena itself ("'a' is an arena ... can't be
  kept here"). Any other `ref(region)` parameter (a string, a struct with
  `region` fields) is region memory, which callers must pass and the
  callee may keep, whether or not it returns a `region` borrow (`h43`,
  `f13`; cgull's `cg_fetch_new` keeps its `method`).
* **`region` is an implicit lifetime of every function**, like a hidden
  Rust generic `'r` (gap `c12`). Inside the function it is a placeholder,
  as a declared lifetime is:
  * Region memory the function didn't open a region for has lifetime
    `region`: a `region` result from a call with no region open (and no
    arena argument), a kept `ref(region)` parameter, and anything read
    out of a `ref(region)`/`mut(region)` field of a parameter's struct
    (`p->name`, `j->items[i]`, `&r->cells[k]`, also nested and through
    owned arrays). A field with another lifetime holds that lifetime's
    loans, not `region`.
  * `'static` outlives `region`, not the reverse: region memory can't go
    in a `'static` place (`saved = p->name` is an error).
  * It can be returned as `ref(region)`/`mut(region)`, and also under the
    lifetime of a parameter whose struct reaches a `region` field: Rust's
    implied bound (`p: &'a T<'r>` gives `'r: 'a`), so `const char
    *name_of(const pr *p) { return p->name; }` checks. No other lifetime
    may take it (`char *upper(const char *s) { return cg_sprintf(...); }`
    is still an error, as in `c03`).
  * Region memory isn't borrowed exclusively: a `mut(region)` pointer read
    through a borrowed parameter is copied out with the region's lifetime,
    not reborrowed from the parameter (the region's pointers already
    alias freely; Rust's arena handles such as `&'r Cell<T>`).
* **At a call, the callee's `region` is the caller's current region**: the
  innermost region open at the call, else the caller's own `region`. So a
  `region` result borrows that region, a result under the lifetime of a
  parameter that reaches region memory borrows it too (`n =
  name_of(&x); cg_release(m); use(n)` is caught), and so does a struct
  result that reaches a `region` field (`pr make(void)`). Region memory a
  call is given (a kept `ref(region)` argument, or what a struct argument
  reaches) flows into the struct arguments it may be stored in
  (`set_name(&x, cg_sprintf(...))` makes `x` hold it), and so does memory
  the callee allocates from its own `region`, the current one (`h42`).
  A function that stores into a `ref(region)` global (or calls one that
  does, in the same file, without opening a region of its own) may store
  the current region's memory there, so calling it with a region opened
  in the caller open is an error (`h56`; the front end works this out
  from the bodies, so a callee without a body in the file isn't known to).
* **Nested regions.** A function that opens a region has two kinds of
  region memory alive: its own `region` (from its parameters and callers,
  the outer region) and the regions it opened (inner). Inner memory can't
  outlive the release (above), can't be returned, and can't be stored
  where the caller can see it: through a parameter's pointer or a local
  alias of one (`p->name = cg_sprintf(...)`, `*p = x`), in a global, or
  through a call that stores it into such a struct (`set_name(p,
  cg_sprintf(...))`): "storing memory from a region opened in this
  function where the caller can see it". Outer memory may go anywhere a
  `region` borrow may, before or after the release. A local struct may
  hold inner memory: the release check catches a later use. Loops that
  mark and release per iteration work as before; each iteration's
  memory is the inner region of that iteration.
* **Annotated globals.** A store into a `ref(static)`/`ref(region)`
  global (or a field of one) is checked like a store into caller-visible
  memory. A store into an owned global (`static T *own g;`) moves the
  owner (`f14`), and an owner whose struct holds region memory can't go
  there or anywhere else the caller can see (`h44`). Otherwise globals
  still aren't flow-tracked (`k01`).
* **Unannotated pointers** take the defaults (see "Defaults"). Struct
  fields are the exception: an unannotated pointer field is an error.
  An unannotated pointer stored in memory (an element of a local array,
  `*pp`, a field of a system struct) borrows what is stored, shared, so
  that can't be freed or go out of scope while it's held (also through
  an initializer or compound literal of a system struct). Writing through
  a pointer read back out of such a slot, or lending it mutably, is a
  mutable use of what it borrows. A shared borrow can't be parked in a
  mutable slot (`t[0] = strchr(s, c)` with `s` shared). (A fresh owned
  pointer stored there is taken as given away.)
* **`&owner` for `T **`.** Passing the address of an owned pointer for a
  checked `T **` parameter is an error: the callee may store a borrowed
  pointer where the caller keeps an owner. Declare it `T *own *`.
* **`ref(static)`** parameters, fields and variables only take borrows
  that live forever: string literals, globals, `ref(static)` results and
  parameters. A local, heap data or a parameter of another lifetime is an
  error.
* **Jumping over a declaration** (`goto out;` past `char *own buf =
  malloc(..)`, or a `switch` case past it) leaves the variable
  uninitialized on that path, so `out: free(buf);` is an error.
* **Function pointers** never need annotations. A call through one is
  checked against the pointer's type, with the same defaults as a
  function declaration; a function pointer type from a system header is
  trusted like a function declared there (see "Libraries"). Converting a function to a function
  pointer type (initializing, assigning, passing, returning, a struct or
  array initializer, a cast) requires the two to agree on `own`, and on
  `mut` where the type says `ref`, for every parameter and the result,
  as Rust requires `fn` types to match: `void (*f)(struct sb *) =
  sb_free;` is an error, since calls through `f` would be checked as
  borrows. (An argument for a system function's parameter is trusted.)
* **libc** needs no annotated headers: lendle has a built-in table for
  unannotated functions declared in system headers. `malloc`, `calloc`,
  `aligned_alloc`, `memalign`, `valloc`, `strdup`, `strndup`, `wcsdup`,
  `fopen`, `fdopen`, `tmpfile`, `fmemopen`, `popen`, `opendir`,
  `fdopendir`, `open_memstream`, `tempnam`, `canonicalize_file_name`,
  `get_current_dir_name` and `backtrace_symbols` return owned pointers,
  and so do `realpath` and `getcwd` given a NULL buffer (`calloc`'s with null owned
  fields; `memset(p, 0, n)` nulls them too, and re-initialises a struct
  whose fields were dropped, like `*p = (T){0}`). `free`, `fclose`,
  `pclose`, `closedir`, `endmntent`, `freeaddrinfo` and `freeifaddrs`
  consume their argument. `realloc` and `reallocarray` return a new owner
  and take their argument only when they succeed: on NULL the old block
  is still yours, so `p = realloc(p, n)` is an error (it leaks `p` on
  failure; use a temporary). `memmove`'s arguments may overlap;
  `memcpy`'s may not. `getline`, `getdelim`, `asprintf`, `vasprintf`,
  `posix_memalign`, `getaddrinfo` and `getifaddrs` fill an owned
  out-parameter (`char *own *`), so the buffer must be freed. `scanf` and its relatives write through the
  pointers in their variadic part (mutable borrows). `strchr`, `strrchr`,
  `strstr`, `strpbrk`, `memchr`, `memrchr`, `strchrnul`, `rawmemchr`,
  `strcasestr`, `memmem`, `index` and `rindex` return a shared borrow
  when their argument is one, so their `char *` result can't be written
  through (`*q++ = 0` included); `strtol` and its relatives make their
  `endptr` variable shared when the string is, and a borrow of the
  string only (it is always set, so its old loans go and `&end` isn't a
  use). `strtok_r`'s `saveptr` and `strsep`'s `*stringp` borrow the
  string, and so do their results (not the delimiters). Any other
  trusted function given `&q` for a `T **` parameter may store a pointer
  into its other arguments there. A few keep a pointer after the call:
  `setvbuf`'s buffer, `putenv`'s string, `strtok`'s string,
  `pthread_create`'s argument, `on_exit`'s, a thread's
  stack, `aio_*` control blocks, the `sigevent` given to `timer_create`
  (docs/core.md lists them all); what they are given must be an owner
  (which moves in) or static data. Those that return 0 on success
  (`pthread_create`, `setvbuf`, `putenv`) take an owner only when they
  succeed, so `if (pthread_create(&t, NULL, run, arg) != 0) free(arg);`
  is right. Any other libc function borrows its
  pointer arguments for the call (`mut` if the parameter points to
  non-const), and the pointer it returns is assumed to borrow from all
  of them (so `strchr(line, ',')` borrows `line`). A redeclaration with annotations
  overrides all of this. (A table rather than a force-included header of
  annotated prototypes: such a header would have to include `<stdio.h>`
  and `<stdlib.h>` ahead of the file's own includes, which breaks files
  that set feature macros like `_POSIX_C_SOURCE` first.)

### Bounds and slice types

Bounds are checked by default, in every checked file. `#pragma lendle
no_bounds` turns that off for the code written in its file (a header's
pragma covers the header only), and `--no-bounds` for every file except
one with `#pragma lendle bounds` (which keeps its file checked; a file
with both pragmas is checked). `--bounds` is accepted and does nothing,
since this is the default. Lendle has no way to tell
how many elements a plain pointer points to, so it doesn't guess:

* **Indexing and pointer arithmetic are errors** (`[bounds]`): `p[i]`,
  `p + n`, `n + p`, `p - n`, `p++`, `p += n` and `*(p + i)`, on any
  pointer that isn't raw. `p[0]` and `p + 0` are fine (they are `*p` and
  `p`), and so is `p - q`: subtracting two pointers reads no memory.
  Lendle adds no checks of its own; the way out is a slice type, or
  `unsafe` before the statement.
* **Arrays of a known size** take a constant index or offset in range:
  `a[3]` into `int a[8]` is fine, `a[8]` and `a[-1]` are errors ("index 8
  is out of bounds: 'a' has 8 elements"). A variable-length array or a
  flexible array member has no size lendle knows, so any index into one
  is an error. A string literal counts as an array.
* **Counting loops**: a variable index into an array is an error, except
  in `for (i = k; i < n; i++)` with integer constants `k >= 0` and `n`
  (also `i <= n`, `n > i`, `n >= i`, `++i`, `i += 1`, and `n` written as
  `sizeof a / sizeof a[0]` or an `ARRAY_SIZE` macro), where `i` is a
  local integer whose address is never taken, `n` fits its type, and the
  body doesn't write `i` and has no label or `case` a jump could enter
  by. In that body an index or offset that is `i`, `i + c` or `i - c`
  (`c` a constant) is checked against the array's size at both ends of
  the loop: `a[i]` with `i < 8` into `int a[8]` is fine, `i <= 8` is an
  error ("index into 'a' can be out of bounds: its loop takes the index
  from 0 to 8, and 'a' has 8 elements"). Any other loop (a variable
  bound, a step of 2, counting down, a body that changes `i`) is no
  counting loop, and its index is an error like any variable index
  (`tests/unit/bounds_loops.c`).
* **A slice type** pairs a pointer with its length: `struct buf { char
  *ptr; size_t len; } slice(ptr, len);`. The first field named is the
  pointer to the elements, or an array field holding them (a fixed-size
  buffer, `char buf[64]`, or a flexible array member), the second an
  integer, the number of elements (`[annotation-arg]` otherwise). The
  type works with every other annotation: `own`, `ref(a)`, `struct lifetimes(a) view { const int
  *ref(a) ptr; size_t len; } slice(ptr, len);`.
* **Its own functions**, marked `slice_impl(buf)` in front of the
  declaration (`slice_impl(buf, text)` for several types), are trusted:
  they may index and offset any pointer, and set the fields of the types
  they name, as `unsafe` code may. Lendle doesn't check that a getter
  compares the index with the length; that is the getter's job, and the
  point of keeping these functions few and small. Everything else about
  them (ownership, borrows, lifetimes) is checked as usual.
* **Outside its own functions**, a slice type's pointer may be read and
  passed on (`memcpy(out, b.ptr, b.len)`, `free(b.ptr)` in a function
  that owns it), but indexing, offsetting or dereferencing it is an error
  (`[bounds]`: "'b.ptr' is the pointer of slice type 'struct buf'"), and
  so is setting either field, taking its address or initializing it with
  anything but zero (`[slice-field]`): only the type's own functions keep
  the pointer and the length in step. That is what makes the length
  worth trusting: every getter's check compares an index with `len`, so
  if any code could store a length, one wrong store would make every
  check pass an index past the end. A slice value may be passed and
  returned whole, under the usual ownership rules.
* **Borrows** of a slice's buffer follow the usual rules: a pointer or a
  sub-slice a getter hands back borrows the slice (by its signature, as
  any function's result does), so it dies when the buffer is grown by
  `realloc`, freed or moved, and a `mut` borrow of the slice excludes
  every other use (`tests/unit/slices.c`).
* **`unsafe` before a statement** permits `[bounds]` and `[slice-field]`
  there, so one line can index a plain pointer it knows the size of
  (`unsafe const char *path = argv[1];`). Raw pointers (`T *raw`) may
  be offset and compared without it, since reading through one already
  needs `unsafe`. Macros from system headers are trusted, as their
  functions are.

A getter that checks and aborts is the usual shape:

```c
struct ints { int *own ptr; size_t len; } slice(ptr, len);

slice_impl(ints) static inline int ints_get(const struct ints *s, size_t i) {
  if (i >= s->len) abort();
  return s->ptr[i];
}

int sum(const struct ints *s) {
  int t = 0;
  for (size_t i = 0; i < s->len; i++)
    t += ints_get(s, i);
  return t;
}
```

With the getter `static inline` in a header, gcc and clang at `-O2` see
that `i < s->len` already holds in the loop and drop the getter's
comparison, so the loop has no `abort` left; it stays only where an index
can't be proved in range. A for-each macro over the getter, an iterator
(a struct holding a borrow of the slice and an index, whose `next` is one
of the slice type's own functions) or a callback (`vec_each(v, fn,
ctx)`, also a `slice_impl`) are the other ways to loop. In a normal build
`slice(...)` and `slice_impl(...)` expand to nothing, so lendle adds no
code, and the machine code is the same as the annotation-free text's
(`make test` compares it for `slices.c` and `heartbleed.c`).

Not covered: library functions that take a pointer and a length
(`memcpy(dst, b.ptr, n)` with `n > b.len`, `fwrite`, `read`) are
trusted like other system functions, so the length passed isn't checked
against the slice's; nor are the string functions' own loops. A slice
type's own functions aren't checked at all for bounds, and nothing
checks that the length a constructor sets matches what it allocated.

## The demos

Each lives in `demos/<name>/<name>.c`. Bug variants are `#ifdef BUG_...`
blocks, so each is a small, realistic edit of the working program, with the
expected diagnostic in a comment. `input.txt`, `args.txt` and `expected.txt`
drive the run test.

Bounds are checked in `rpn` and `strbuild`, whose builder is a slice type
(`slice(data, len)`, with `slice_impl` functions that grow it, append to
it and view it from an offset). `wc`, `revlines`, `fields` and `tokenize`
walk their text with plain pointers and indexes, which bounds checking
refuses outside a slice type; they are about ownership, so they opt out
with `#pragma lendle no_bounds`, the way a project would while it moves
its buffers to slice types.

| Demo | What it does | What it shows | Bug variants |
|---|---|---|---|
| `rpn` | RPN calculator on a linked-list stack | owned `next` fields, moving nodes in and out of a borrowed struct, freeing a list | push forgets to link, pop loses the rest of the list, pop reads a freed node, free loop UAF, leak on the error path, use after `stack_free` |
| `wc` | line/word/byte count + longest word | realloc'd owned buffer, a function returning a borrow into it (NLL: mutate again once the borrow is dead) | stale pointer after realloc, return a local array, mutate/free while the word is borrowed, leak on empty input, double free |
| `strbuild` | string builder joining argv into a sentence | iterator invalidation: views vs append (which may realloc); the builder as a slice type | view kept across append, `sb_append(sb, sb_view(sb))`, reserve loses the buffer, `sb_free` leaks the data, use after `sb_finish`, leak |
| `revlines` | prints lines in reverse (tac) | an owned, realloc'd array of `struct LT(line, _)` whose fields borrow the input buffer | mutate the buffer while the table is used, free it while the table is used, leak |
| `fields` | `cut -d, -fN \| uniq` | struct lifetime iterator; `split_next` with lifetimes `a` (the line) and `b` (the iterator) | keep a borrowed field across `fgets` (must copy), clobber the line, return the iterator instead of the field, leak |
| `tokenize` | tokenizer with a per-line arena | regions: `arena_mark`/`arena_release`, allocations in the innermost region, `unsafe` arena internals | keep a token after release, `continue` between mark and release, `break` with the region open, return inside a region, free the arena while tokens are alive |

### Sample diagnostics (one or two per demo)

```
$ lendle demos/rpn/rpn.c -- -Iinclude -DBUG_POP_LOSE_REST
demos/rpn/rpn.c:58:3: error: freeing 'n' leaks 'n->next', which it owns
   58 |   free(n);
      |   ^
demos/rpn/rpn.c:60:3: error: 's->head' is moved out of a borrowed struct and not replaced before returning
   60 |   return true;
      |   ^
demos/rpn/rpn.c:55:3: note: moved here
   55 |   struct node *own n = s->head;
      |   ^

$ lendle demos/rpn/rpn.c -- -Iinclude -DBUG_PUSH_OVERWRITE
demos/rpn/rpn.c:48:3: error: assigning to 's->head' leaks the owned pointer it held
demos/rpn/rpn.c:48:3: error: cannot move 'n' while 'n->next' is moved out or uninitialized

$ lendle demos/wc/wc.c -- -Iinclude -DBUG_STALE_AFTER_REALLOC
demos/wc/wc.c:33:7: error: use of moved value 'buf'
   33 |       buf[len] = '\0';
      |       ^
demos/wc/wc.c:27:30: note: moved here
   27 |       char *bigger = realloc(buf, cap);
      |                              ^

$ lendle demos/strbuild/strbuild.c -- -Iinclude -DBUG_VIEW_ACROSS_APPEND
demos/strbuild/strbuild.c:103:15: error: cannot borrow '*sb' as mutable because it is also borrowed as shared
  103 |     sb_append(sb, word);
      |               ^
demos/strbuild/strbuild.c:100:34: note: borrow of '*sb' created here
  100 |     const char *before = sb_view(sb);
      |                                  ^
demos/strbuild/strbuild.c:104:31: note: borrow later used here
  104 |     printf("%2d: %s|%s\n", i, before, sb_view_from(sb, had));
      |                               ^

$ lendle demos/strbuild/strbuild.c -- -Iinclude -DBUG_APPEND_SELF
demos/strbuild/strbuild.c:112:17: error: cannot borrow '*sb' as mutable because another argument of the same call borrows it
  112 |   sb_append(sb, sb_view(sb));
      |                 ^
demos/strbuild/strbuild.c:112:13: note: borrow of '*sb' created here

$ lendle demos/revlines/revlines.c -- -Iinclude -DBUG_TABLE_OUTLIVES_TEXT
demos/revlines/revlines.c:91:3: error: cannot free 'text' because it is borrowed
   91 |   free(text);
      |   ^
demos/revlines/revlines.c:65:3: note: borrow of '*text' created here
   65 |   const char *p = text;
      |   ^
demos/revlines/revlines.c:92:32: note: borrow later used here
   92 |   printf("first: %.*s\n", (int)lines[0].len, lines[0].start);
      |                                ^

$ lendle demos/fields/fields.c -- -Iinclude -DBUG_KEEP_BORROW
demos/fields/fields.c:63:16: error: cannot borrow 'line' as mutable because it is also borrowed as shared
   63 |   while (fgets(line, sizeof line, stdin)) {
      |                ^
demos/fields/fields.c:65:44: note: borrow of 'line' created here
   65 |     struct LT(splitter, _) it = split_init(line, ',');
      |                                            ^
demos/fields/fields.c:79:9: note: borrow later used here
   79 |     if (prev && prev_len == len && memcmp(prev, field, len) == 0)
      |         ^
demos/fields/fields.c:64:5: error: cannot assign to 'line[]' because it is borrowed

$ lendle demos/tokenize/tokenize.c -- -Iinclude -DBUG_KEEP_TOKEN
demos/tokenize/tokenize.c:170:5: error: region released while 'first' still points into it
  170 |     arena_release(a, m);
      |     ^
demos/tokenize/tokenize.c:141:31: note: allocated from the region here
  141 |     struct LT(tokens, _) ts = tokenize(a, line);
      |                               ^
demos/tokenize/tokenize.c:173:7: note: borrow later used here
  173 |   if (first)
      |       ^

$ lendle demos/tokenize/tokenize.c -- -Iinclude -DBUG_SKIP_COMMENT
demos/tokenize/tokenize.c:139:7: error: open regions differ between the paths that meet here
  139 |       continue;
      |       ^
demos/tokenize/tokenize.c:136:16: note: this region is open on one path but not the other
  136 |     size_t m = arena_mark(a);
      |                ^
```

## Tests

`make test` runs `tests/run_tests.py`:

* **Unit tests** (`tests/unit/*.c`): small functions, each either clean or
  carrying `// expect-error: <text>` on the line where the error must appear,
  like `clang -verify`. Every expected error must be reported and nothing
  else may be. Expectations can also sit in a header next to the test that
  it includes (`#include "x.h"`), for errors reported in that header.
  `defaults.c` is plain unannotated C (the defaults, return elision and its
  errors); `unsafe_levels.c` with `unsafe_lib.h` covers the three `unsafe`
  levels; `headers.c` covers a checked header (`headers_checked.h`, whose
  errors are reported), a trusted one (`headers_system.h`, marked with
  `#pragma clang system_header`) and libc's built-in signatures.
  `bounds*.c`, `slices.c` and `heartbleed.c` cover bounds checking and
  slice types (`bounds_loops.c` the counting loops); a test that needs
  options writes them in a `// lendle-args: --no-bounds` line. Tests of
  other rules whose indexing is incidental say `#pragma lendle
  no_bounds`, with a one-line reason. `unsafe_levels.c`, `headers.c`,
  `slices.c` and `heartbleed.c` must also build with gcc and clang
  without lendle and give the same machine code as their annotation-free
  text.
* **Stub headers** (`tests/stubs/*.c`): code using a library through
  its stubs/ header, written as unit tests. `// needs-header: zlib.h`
  skips the file where that header isn't installed, `// clang-args:
  -include stubs/zlib.h` gives the compiler flags (paths from the
  repository), and `LENDLE_TEST_ISYSTEM` adds directories to search.
* **Demos**: (a) build with gcc and clang at `-O2 -Wall -Wextra -Werror`, run
  them, and compare the output with `expected.txt`; (b) run the checker on
  the correct version, which must give zero diagnostics; (c) run it once per
  bug variant (`-DBUG_X`; expectations are written `expect-error(BUG_X):`).
* **Same machine code**: for every demo, strip the annotations out of the
  source textually, compile both versions with gcc and with clang at `-O2`,
  and diff `objdump -d`. They are identical.

* **Self-check**: every file of the C checker core (`core/`) must pass
  `lendle` (checked by default, headers included) with no diagnostics at
  all, bounds included; none may opt out with `#pragma lendle
  unsafe(file)`, an `unsafe` function or `#pragma lendle no_bounds`, and
  the number of `unsafe { }` blocks may not exceed 2 (see "Self-check"
  below).

* **Gap cases** (`tests/gaps/*.c`): the 141 cases of five reviews against
  Rust's rules, the 13 of the cgull trial, 11 of the curl trial and 7 of
  a third trial and 5 of calls lendle can't see
  (`tests/gaps/README.md`), the
  perf cases among them (a perf case may set its own time cap with
  `// time-limit: N`). Besides `expect-error:`, these use two
  markers that flip: `// known-gap: <text>` (Rust rejects this, lendle
  doesn't yet; the test fails once lendle reports it, so the marker gets
  changed to `expect-error`) and `// known-fp: <text>` (lendle wrongly
  reports it; the test fails once it stops). The runner prints how many of
  each are left. `python3 tests/run_tests.py gaps` runs just these.

* **The matrix** (`tools/matrix.py`, also `make matrix`): 622 generated
  cells, one per primitive or annotation per context (local, field,
  nested field, heap, parameter, owned parameter, out-parameter, global,
  array element, `c ? &a : &b`; definition vs prototype; each way C tests
  a status; each way C spells a place, reaches it, spells its type or
  produces its value; each way a pointer is kept in a field or element
  and used through either name; elements through a pointer; where the
  holder of a put-back duty lives; how a callee reaches a holder; a
  cursor tied to its buffer or to the result, in each place and
  position; a raw pointer in each place, spelling and position, and a
  raw slot, an integer or an atomic in each position; indexing and
  pointer arithmetic in each place and spelling, arrays of each kind,
  counting loops and their near misses, and a slice type's fields
  inside and outside its functions), each
  a bad function that must report the expected error and an ok function
  that must be clean. 77 have Rust twins, which `make matrix` compiles
  with `rustc` to check the verdict is Rust's. Known wrong cells (14
  known gaps: globals and array elements) carry a reason and flip like
  the gap markers. See
  `docs/core.md`.

Every lendle run in the tests is capped at 1500 MB of address space
(`TEST_MEM_MB`) and 120 seconds, so a runaway analysis fails its test
instead of taking the machine down.

Current result: **976 passed, 0 failed** (6 demos with 30 bug variants, 63
unit-test files, 4 of them also built without lendle, 7 self-check files
plus the unsafe-block budget, 195 gap cases (198 runs) with 36 known-gap
and 9 known-fp markers left, and 622 matrix cells with 14 known gaps).
The runner also fails a test whose lendle run runs out of memory, crashes
or times out.

## How it works

Lendle has two halves joined by a small IR in plain C structs:

```
 C source ──► front end (C++, clang) ──► IR (include/lendle_ir.h) ──► checker core (C) ──► diagnostics
              parse, pragmas, unsafe,     types, signatures,      places, loans,          back through
              annotations, CFG            vars, blocks, nodes     liveness, dataflow      clang's engine
```

* **Front end** (`tool/`, C++). `tool/main.cpp` runs a `ClangTool` over the
  files with a fixed compilation database. The `FrontendAction` registers a
  `PragmaHandler` for `#pragma lendle unsafe` (and the old `checked`, a
  no-op, and `unchecked`). The `unsafe` macro is `_Pragma("lendle unsafe")`;
  what it marks is found by source position: the block whose `{` follows
  it, or the function whose name is the next thing after it with no `;`,
  `{` or `}` in between. A declaration is checked unless clang says it is in
  a system header or its file says `unsafe(file)`, and each signature in
  the IR records where it came from (system header, unsafe file, unsafe
  function, `main`). `tool/Annotations.cpp` reads the annotations:
  `annotate_type` attributes survive as `AttributedType` sugar, and the
  reader peels it level by level (typedefs included) to find which pointer
  level an annotation belongs to; lifetime lists and region markers are
  `AnnotateAttr`s on declarations. `tool/Frontend.cpp` then lowers the
  translation unit: it builds `clang::CFG` for each function with
  `AddLifetime` (scope-end markers on every exit path, including early
  returns, `break` and `goto`) and `setAllAlwaysAdd` (every subexpression
  is its own element, in evaluation order), and writes it out as IR. It
  also turns the core's diagnostics back into clang diagnostics, with the
  same text, locations, ranges and notes as before the split.
* **IR** (`include/lendle_ir.h`, plain C, shared by both halves). A `lendle_tu`
  holds interned strings, types (with their pointer annotations), records
  and fields, function signatures (lifetime lists, region markers), the
  declarations to check, and the functions. A function is its variables
  plus CFG blocks (successors, predecessors, a recognised null test on the
  terminator); a block is a list of elements, each "evaluate node N" or
  "lifetime of variable V ends". Nodes mirror clang's expressions without
  the parentheses, plus declaration and return statements, and carry the
  few facts about their parent that the analysis needs (null pointer
  constant, discarded, assignment target, dereferenced, ...). Locations are
  small integers; the front end keeps the table that maps them back to
  `SourceLocation`s. `lendle --dump-ir file.c` prints it:

  ```
  fn first (sig 0) params: v0  entry B2 exit B0
    v0 p param : t1 ptr ref(_) const  @2
    B1 succs: B0 preds: B2
      n0 var v0  : t1 ptr ref(_) const  @3
      n1 icast ltor n0 deref-base  : t1 ptr ref(_) const  @3
      n3 index n1  : t2  @3
      n4 icast ltor n3  : t0  @3
      n5 return n4  @5
  ```
* **Checker core** (`core/`, C17/C23, checked by lendle itself). It
  does the whole analysis; each function gets an arena region
  (`arena_mark`/`arena_release`) that is dropped when the function is done.
  `check.c` builds signatures (libc builtins for system headers, the
  defaults for unannotated parameters and results, elision) and checks
  declarations; `analyze.c` analyses function bodies. Before the dataflow,
  `infer_vars` gives every variable its annotation with the defaults
  applied (parameters from the signature; unannotated locals `own` if a
  call returning `own` is stored in them, else a shared or mutable borrow),
  and the analysis reads variables' annotations from there:
  1. backward **liveness** of local variables (bit vectors over variable
     ids, solved with a worklist). The "borrow later used here" note points
     at the nearest later use, found by a breadth-first search forward from
     the conflict, the way rustc's `find_use` does;
  2. forward **dataflow** to a fixpoint, in reverse postorder. The state
     holds:
     * the ownership state of each owned place (a may-set of uninit, init,
       moved, freed, null and unknown);
     * per variable, the set of **loans** its value may carry: "outer" for
       the pointer itself, "inner" for borrows stored inside what it points
       to or inside a struct value;
     * the integer tags from `region_mark` calls;
     * the stack of open regions.

     Branch conditions refine null-ness on each edge.
  3. a **reporting pass** over the fixed point. A loan is *in scope* at a
     point if some variable that is live after that point may hold it.
     Every access is checked against the loans in scope: read, write, move,
     free, borrow, storage end, and region release. Moves, leaks, region
     balance and return rules are checked along the way.

  `dump.c` is the `--dump-ir` printer.
* **Places** are a local variable plus a path of field, deref and index
  steps (`s->head` is `s, *, .head`), interned as a trie. Two places
  conflict when one is a prefix of the other. Loan sets are immutable
  sorted arrays shared between states.

### Where it differs from the plan

* **Loan sets instead of region variables and outlives constraints.**
  Instead of inferring a region per reference and solving outlives
  constraints by graph reachability, loans are propagated along assignments
  as sets (Polonius-style subset propagation). A borrow made through another
  borrow inherits that borrow's loans, which is the reachability. For
  intraprocedural code this gives the same answers as NLL's location-based
  regions, with less machinery, and it makes the notes ("created here",
  "later used here") easy to produce.

## Self-check

The checker core is written in the dialect it checks. Every file in
`core/` (and the IR header `include/lendle_ir.h`) is checked like any
other code, by default, and `make test` runs lendle over each `core/*.c`
(with the headers it includes) and requires zero diagnostics:

```sh
for f in core/*.c; do build/lendle $f -- -Iinclude; done   # silent
```

Bounds are checked in every file; the test runner fails any core file
that says `#pragma lendle no_bounds`. The IR's tables are slice types
(`struct lendle_nodes`, `struct lendle_vars`, ... in `lendle_ir.h`), and
so are the core's own arrays: `core/slices.h` has the getters for the
IR's (`ir_node(fn->nodes, i)`, `ir_str(tu->strs, s)`, ...) and the
macros that declare the core's (`SLICE`, `SLICE_PTR`, and `VEC` for the
growable ones: places, loans, the states' maps). Only a type's own
functions index it, and each checks the index: one out of range stops
lendle with an internal error instead of reading past the end. A few
fixed-size scratch buffers are slice types over an array field (`struct
sjoins` and `struct rgroups` in `analyze.c`), sets are a slice type over
their flexible array member, and the table of reported diagnostics is
the slice type `struct diags`. None of it needs `unsafe`: the two
`unsafe` blocks are the arena's.

It's an honest check, not a formality. Deleting a `free(D->seen)` from
`check.c`, using a buffer after freeing it, indexing a slice's pointer
outside its functions, or leaving a pointer field unannotated all make
it fail. The core is about 12,000 lines; the largest file, `analyze.c`,
is checked in under half a second.

Function pointer calls being checked against the pointer's type turned
up one real gap in the core: the diagnostics callback `lendle_emit_fn`
took an unannotated `void *ctx`, a mutable borrow by default, while
`check.c` passes it a `ref(static)` context. Its type now says `void
*ref(_) ctx`.

With checking on by default, the core dropped every annotation the
defaults cover: 559 `own`/`ref(..)`/`mut(..)` annotations before, 154 now
(the demos went from 87 to 32). What's left says what the defaults can't:
the `r` lifetime that ties everything per-function to the arena (`const
struct LT(fa, r) *F` still names `r`, but `F` itself needs no `ref(_)`),
results that borrow from one of several inputs, owned fields and
transfers, `ref(static)` in the IR, and two-level pointers.

### `unsafe` blocks: 2

Both are in `core/arena.c`, and they are the same pattern:

1. `arena_release(const struct arena *a, size_t mark)`
2. `arena_alloc(const struct arena *ref(region) a, size_t n)`

The region annotations require the arena to be passed as a shared `ref`.
Allocations borrow the arena under the `region` lifetime, and many of them
are alive at once. Yet both functions have to change the chunk list
behind that shared reference. This is interior mutability (Rust's `Cell`
or `UnsafeCell` inside a bump allocator such as `bumpalo`), and lendle.h
has no way to say it. Each block casts the `const` away and touches only
the chunk list. Nothing else in the core needs `unsafe`. The test runner
counts the blocks (comments stripped), so a third one fails `make test`
until this section is updated, and it rejects `unsafe` functions and
`unsafe(file)` in the core outright.

### Dogfooding findings

Porting about 3,800 lines of real C to the checked dialect turned up
these. Five were checker bugs or gaps, fixed in separate commits, each
with a unit test, and none of them changes any earlier output. The others
are genuine aliasing that Rust rejects too, or features the annotations
lack.

**Fixed in the checker:**

1. **Borrows of data behind a shared reference** (`&F->tu->records[i]`
   kept while `F` is used mutably). *Said:* "cannot borrow '*F' as mutable
   because it is also borrowed as shared", 32 times in `analyze.c`. A
   reborrow through a `ref` depends only on that reference, and Rust
   accepts it. *Fix:* loans whose place goes through a deref of a `ref`
   pointer never conflict (`tests/unit/reborrow_fields.c`).
2. **Returning a reborrow kept in a local struct** (`return b.s;` where
   `b` is a local string builder whose `s` is `char *mut(r)`). *Said:*
   "returning a reference to local variable '*b.s'". *Fix:* a deref
   through a borrowed pointer anywhere in the path, not only first, is a
   reborrow.
3. **Loans that survive reassignment.** These were `p = advance(p); *p =
   'x';` and a fresh `arena_alloc` per loop iteration stored into a
   struct. *Said:* "cannot assign to '*args' because it is borrowed": the
   loan from the previous iteration was still alive. *Fix:* assigning a
   pointer variable ends the loans of places reached through its old value,
   and a plain assignment is a shallow write, as in Rust's NLL
   (`tests/unit/reassign.c`).
4. **Missed leak: freeing a malloc'd struct whose fields were stored.**
   `D = malloc(...); D->seen = malloc(...); free(D);` passed. The
   "fresh from malloc, nothing stored yet" shortcut applied even after
   stores. Found because deleting `free(D->seen)` from `check.c` didn't
   fail the self-check. *Fix:* drop the shortcut
   (`tests/unit/fresh_fields.c`).
5. **Missed leak: a local struct passed by `mut`.** In `struct d D;
   D.seen = malloc(4); use(&D);`, the call made D's fields "unknown", and
   unknown fields are never reported as leaks. *Fix:* after a `mut` borrow
   of a local struct, its direct owned fields are still owned
   (`tests/unit/local_fields.c`). Nested structs are still not re-marked.

**Genuine aliasing, rewritten (Rust rejects these too):**

6. **`memmove` within one array** (`memmove(&v[i+1], &v[i], n)`). *Said:*
   "cannot borrow '*m->v' as mutable because another argument of the same
   call borrows it". Places are index-insensitive, and the call needs one
   `mut` and one `ref` into the same array. Rust has `copy_within` for
   this. *Rewritten* as element loops. *Would fix it:* a
   `copy_within`-style builtin, or index-sensitive places.
7. **A reborrow held across `&mut` of its owner** (`const uint64_t *cur =
   F->cur;` then `scope_add(F)`, then reading `cur`). *Said:* "cannot
   borrow '*F' as mutable more than once at a time". This is real: the
   callee could replace `F->cur`. *Rewritten* to re-read `F->cur[w]`.
8. **Passing a struct and a pointer into it** (`build_sig(&T,
   &T.sigs[i])`). *Said:* "cannot borrow '*T->sigs' as mutable because
   another argument of the same call borrows it". *Rewritten* to build
   into a local array and assign `T.sigs` afterwards.

**Not expressible (workarounds in the code):**

9. **Interior mutability** (the arena). See the two `unsafe` blocks
   above. *Would fix it:* a `cell` field qualifier that may be written
   through a `ref`.
10. **Arrays of structs with owned fields.** The usual drop loop
    `for (i...) free(a[i].s); free(a);` is rejected with "double free of
    'a->s'" inside the loop and "freeing 'a' leaks 'a->s', which it owns"
    at the end. Places are index-insensitive, so every `a[i].s` is the one
    place `a->s`. The core avoids the pattern: everything per-function lives
    in the arena, and the one owned buffer is a plain `uint64_t` hash table.
    *Would fix it:* per-element ownership, or an "array of owners"
    annotation with a drop loop the checker recognises.
11. **Owned fields of a struct held by value in a local**, such as
    `struct diags D` with `uint64_t *own seen`. These are fully
    leak-checked only while D's fields are handled in the function itself.
    Nested struct members passed by `mut` are still trusted (see 5). The
    core heap-allocates `D` (`struct diags *own`), which is fully tracked.
    *Would fix it:* field-sensitive ownership through calls, or a `Drop`
    equivalent. (`T *drop p` exists now, since the cgull trial; the core
    keeps the heap-allocated `D`, which needs no destructor function.)
12. **Lifetimes are invariant and can't be related.** Everything
    per-function takes the single arena lifetime `r`. That works because
    all of it lives in one region, but it means a short-lived scratch
    buffer can't be given a shorter lifetime than the state it's used
    with. *Would fix it:* outlives bounds (`'a: 'b`).

## Performance

`make bench` generates large inputs (`bench/gen.py`) and times lendle
against `clang -fsyntax-only` on the same file (`bench/run.py`; every run is
capped at 1500 MB of address space, `BENCH_MEM_MB` to change it, and at
`BENCH_TIMEOUT` seconds, default 60). The cases:

* `many:N`: N small functions (a string-buffer module, copied N times);
* `straight:N`: one function with N blocks of borrow/own code in a row;
* `loop:N`: the same N blocks inside a `while` loop;
* `switch:N`: N cases in one `switch`;
* `wide:N`: N owned pointers all live at once across N branches (the worst
  case: the state really is N places big at every one of the N points).

`lendle --profile` prints where the time went (CFG, liveness, fixpoint,
reporting, join, transfer).

Before and after the speedup (homelab2, wall clock):

| case | before | after | clang -fsyntax-only |
|---|---|---|---|
| many:500 | 0.89s | 0.78s | 0.35s |
| straight:100 | 0.33s | 0.05s | 0.03s |
| straight:400 | 5.29s | 0.14s | 0.05s |
| straight:1600 | >120s | 0.47s | 0.15s |
| straight:6400 | >120s | 1.99s | 0.54s |
| loop:100 | 0.87s | 0.05s | 0.03s |
| loop:400 | 5.74s | 0.13s | 0.05s |
| loop:1600 | >120s | 0.47s | 0.15s |
| loop:6400 | >timeout/OOM | 1.96s | 0.57s |
| switch:100 | 0.07s | 0.05s | 0.03s |
| switch:400 | 0.30s | 0.14s | 0.05s |
| switch:1600 | 3.59s | 0.49s | 0.15s |
| switch:6400 | 59.31s | 2.09s | 0.60s |
| wide:100 | 0.94s | 0.06s | 0.02s |
| wide:400 | 8.89s | 0.40s | 0.04s |
| wide:1600 | not run | 6.34s | 0.09s |

What changed:

* **State pruning by liveness.** The old state kept an entry for every
  variable ever declared, so a function with N blocks cost O(N^2). At each
  block entry, loans and marks of dead variables are dropped, and so are
  ownership facts for dead roots that can no longer leak (nothing `init`).
  This alone is most of the win.
* **Liveness worklist.** Liveness used to be a round-robin sweep capped at
  100 iterations, which was not only slow but *wrong* for loops whose bodies
  needed more sweeps than that. It is now a worklist over bit vectors.
* **Compact representations.** Places are interned to dense ids. Ownership
  maps and the `fresh` set are sorted vectors, live sets are
  `llvm::BitVector`s, the reporting pass walks a block's liveness backwards
  with one set and an undo log instead of copying a set per element, and
  joins return "changed" so unchanged successors aren't re-queued.

Diagnostics are the same as before on every unit test, demo and bug variant
(diffed in full with `bench/snapshot.sh`), with one exception: the "borrow
later used here" note used to point at whichever use the old sweep happened
to record last, which depended on iteration order. It now points at the
nearest later use. In `fields` with `-DBUG_CLOBBER_LINE` that moves the note
from line 82 (`memcmp`) to line 84 (`printf`); the error itself is the same.

`wide` stays the slow case: it is quadratic by construction, and the
remaining time is in joining and copying N-entry states at every block.
Sharing unchanged state between blocks (persistent maps) would be the next
step.

### The C core

Rewriting the analysis in C (and checking it with itself) made it faster
again. The main causes are the per-function arena (no per-object
`free`), loan sets shared between states instead of copied, and sorted
arrays in place of `std::map`s. Wall clock on homelab2, `make bench`,
before the split (C++ checker, after the speedup above) and now (C++ front
end plus C core, including the checker fixes from the self-check):

| case | C++ checker | C core | clang -fsyntax-only |
|---|---|---|---|
| many:500 | 0.79s | 0.52s | 0.35s |
| straight:400 | 0.13s | 0.09s | 0.05s |
| straight:1600 | 0.46s | 0.27s | 0.14s |
| straight:6400 | 1.98s | 1.11s | 0.55s |
| loop:1600 | 0.46s | 0.28s | 0.15s |
| loop:6400 | 1.92s | 1.11s | 0.55s |
| switch:1600 | 0.48s | 0.29s | 0.16s |
| switch:6400 | 2.09s | 1.20s | 0.57s |
| wide:400 | 0.39s | 0.17s | 0.04s |
| wide:1600 | 6.29s | 2.25s | 0.09s |

The diagnostics are byte-for-byte the same as the C++ checker's on every
unit test, demo, bug variant and bench input (48 files, compared with
`bench/snapshot.sh` output).

### Checked by default

Default checking and inference cost nothing measurable. `make bench`
before (`#pragma lendle checked` in every input) and after, same session
on homelab2, the bench inputs otherwise unchanged:

| case | before | after | clang -fsyntax-only |
|---|---|---|---|
| many:500 | 0.52s | 0.52s | 0.34s |
| straight:6400 | 1.11s | 1.11s | 0.57s |
| loop:6400 | 1.12s | 1.11s | 0.53s |
| switch:6400 | 1.20s | 1.21s | 0.56s |
| wide:400 | 0.16s | 0.16s | 0.04s |
| wide:1600 | 2.19s | 2.23s | 0.09s |

### Closing the Rust-review gaps

The fixes for `tests/gaps` (struct moves, aliases, `?:`, function
pointer signatures, out-parameters, call-result storage, elided struct
lifetimes and the rest) cost nothing measurable. `make bench` before and
after, homelab2:

| case | before | after | clang -fsyntax-only |
|---|---|---|---|
| many:500 | 0.52s | 0.53s | 0.34s |
| straight:1600 | 0.28s | 0.27s | 0.15s |
| straight:6400 | 1.14s | 1.10s | 0.58s |
| loop:1600 | 0.28s | 0.28s | 0.15s |
| loop:6400 | 1.10s | 1.10s | 0.55s |
| switch:1600 | 0.29s | 0.29s | 0.16s |
| switch:6400 | 1.18s | 1.24s | 0.58s |
| wide:400 | 0.16s | 0.17s | 0.04s |
| wide:1600 | 2.26s | 2.27s | 0.09s |

No diagnostic on any unit test, demo or bug variant that existed before
changed (`bench/snapshot.sh`, diffed in full).

### Round 2 of the review

The second review's cases are in `tests/gaps` under its names (`b`
bypasses, `f` false positives, `h` holes, `p` performance, `d` design
notes). All are fixed except `b08` (c) and `k07` (see the limitations).
The perf cases, each capped at 1500 MB and 120 s (homelab2):

| case | before | after |
|---|---|---|
| `p01` alias sets (tree, 48 children) | out of memory (1.1 GB) | 0.03s, 68 MB |
| `p02` fixpoint (chain of 1600) | 44.1s, 151 MB | 3.6s, 151 MB |
| `p03` gave up (1100 rotating vars) | "gave up" after 8.1s | clean, 1.3s, 69 MB |
| `p04` loan sets (100 pointers) | out of memory (1.3 GB) | 1.1s, 346 MB |

What made the difference:

* **Bounded alias sets.** Alias targets are exact or `ALIAS_UNKNOWN`:
  paths deeper than six projections, targets rooted at the variable being
  assigned, and sets over eight entries collapse to "unknown" (which then
  needs the moved-out field put back through the borrow itself), so
  `n = n->children[i]` can't grow new places each sweep.
* **A worklist.** Blocks are re-run only when an incoming edge changed or
  a block whose values they read did, instead of sweeping every block
  until nothing changes.
* **A limit that scales** with places and loans as well as variables.
* **A holder index** (which variables may hold a loan through `v`), so
  reassigning `v` revisits those, not every loan set; loan sets filtered on
  reassignment are built in one allocation; leaf places skip subtree
  scans.

`make bench` before and after round 2:

| case | before | after | clang -fsyntax-only |
|---|---|---|---|
| many:500 | 0.53s | 0.52s | 0.35s |
| straight:1600 | 0.28s | 0.27s | 0.15s |
| straight:6400 | 1.13s | 1.11s | 0.55s |
| loop:1600 | 0.28s | 0.28s | 0.15s |
| loop:6400 | 1.14s | 1.08s | 0.56s |
| switch:1600 | 0.29s | 0.30s | 0.15s |
| switch:6400 | 1.23s | 1.20s | 0.56s |
| wide:400 | 0.16s | 0.16s | 0.04s |
| wide:1600 | 2.26s | 2.00s | 0.10s |

Design calls, each the closest to Rust that C allows:

* **`uninit`** for init functions rather than guessing from names or
  bodies: `T *uninit p` is `&mut MaybeUninit<T>` that must be fully
  written. A plain `T *` stays "initialized", so writing an owner into it
  is still an overwrite.
* **calloc and memset** zero owned fields; `memset` over a struct whose
  owned field holds a pointer is an overwrite (a leak).
* **Function pointer conversions are checked, not tracked**: the
  function's signature must match the pointer type's (own vs. borrow
  either way; a `mut` parameter where the type lends `ref`; the result),
  rather than remembering which function a pointer holds, which wouldn't
  help callbacks or vtables.
* **Exact aliases only** carry moves; anything less exact turns the
  move into an obligation on the borrow (put it back before the borrow
  changes or dies).
* **Argument temporaries live until the call returns**, left to right.
* **`&r->field` through `S<a> *mut(b) r` has lifetime `b`**; `S`'s own
  `a` stays with what the new borrow points to (Rust: `&'b mut
  Field<'a>`).
* **`ref(static)` is enforced**; only string literals, globals and
  `'static` borrows passed in qualify.
* **`&owner` can't be lent as a plain `T **`** (Rust: `&mut Box<T>` isn't
  `&mut &T`).
* **A shared borrow can't go into a mutable slot**: reported at the
  store, as Rust would, not at the later write.

No diagnostic on an existing unit test, demo or bug variant changed. The
new rules found one thing in the core: `state_swap` assigned one state to
another across two elided lifetimes (as `mem::swap` of `State<'x>` and
`State<'y>` would in Rust); it now takes one lifetime. The core still
checks clean with two `unsafe` blocks.

### The cgull trial

Lendle's first real-world trial, on cgull (Matthew's C framework for
Cloudflare Workers, 4,141 lines), found two soundness holes, two
diagnostic bugs and six false positives (report `lendle-on-cgull.md`). The
cases are `tests/gaps/c01`-`c12`. Fixed:

* **Soundness.** `ref(region)` fields and kept parameters took stack
  locals (`c02`); a `region` result returned through an elided lifetime
  lost its region (`c03`). See "Regions" under Rules. (`c12`, found
  while fixing these, is fixed too: see "Regions as an implicit
  lifetime" below.)
* **Diagnostics.** Errors were deduplicated by location and kind, so a
  second leak at the same `}` went unreported (`c01`); now the arguments
  count too, and `-ferror-limit=0` is the default. Annotated
  redeclarations were ignored (`c04`): clang drops the sugar on a C
  redeclaration's merged result type, so lendle now reads the type as
  written (see "Redeclarations"). A header prototype that disagrees with
  its definition is now an error; the re-trial found three in cgull's
  header, which hid the region contract of `cg_fetch_set_body` from user
  code. Two messages were reworded (`c08`).
* **False positives.** `T *drop p` for destructors of caller-owned
  structs (`c05`, the most common one), `T *own *uninit` out-only
  parameters (`c06`), fresh memory from user allocators (`c07`).
  Status-correlated out-parameters, maybe-owned buffers and regions left
  open stay open (`c09`-`c11`, `known-fp`).

Re-running the trial with these fixes (local branch `lendle-trial` in
cgull): `unsafe` sites went from 15 to 11 (lines inside from 36 to 32),
the `strbuf` passed by value at 19 call sites went back to `&a` with
`drop`, and nine `= NULL` initialisations went away with `uninit`.
Annotations went from 214 to 224 (52 to 54 per KLOC): `drop` and `uninit`
replace code changes with annotations, and the soundness fixes asked for
four `ref(region)` parameters in the header and one `mut(region)` result,
all real contracts. Unannotated, cgull gives 384 errors (210 unique)
instead of 381 (207): the three extra were hidden by the old dedupe.

`make bench` before and after (homelab2, same session):

| case | before | after | clang -fsyntax-only |
|---|---|---|---|
| many:500 | 0.53s | 0.53s | 0.35s |
| straight:1600 | 0.27s | 0.27s | 0.15s |
| straight:6400 | 1.10s | 1.11s | 0.56s |
| loop:1600 | 0.28s | 0.28s | 0.16s |
| loop:6400 | 1.11s | 1.09s | 0.55s |
| switch:1600 | 0.29s | 0.29s | 0.15s |
| switch:6400 | 1.18s | 1.18s | 0.56s |
| wide:400 | 0.16s | 0.16s | 0.04s |
| wide:1600 | 1.99s | 2.02s | 0.10s |

Design calls:

* **`drop`, not a destructor attribute on the type.** Rust runs `Drop`
  implicitly; C calls destructors explicitly, so the annotation goes on
  the parameter, as `uninit` does, and the call site is where the fields
  become moved-out. After a drop the fields are *moved*, not uninit, so a
  use or a second drop says "moved here"; an init function (`uninit`) or
  assignments set the struct up again, like assigning to a moved-from
  variable in Rust. A drop through a plain `T *` leaves the caller's
  struct emptied, which is an error at return (Rust can't move out of
  `&mut` either); through another `drop` parameter it is fine.
* **A `ref(region)` parameter is an arena if the function returns a
  `region` borrow, otherwise it is kept.** The arena defines the region's
  lifetime at the call (Rust: `fn alloc<'a>(&'a self) -> &'a T`), a sink
  needs it (`fn set(&mut self, x: &'r T)`). This keeps `pool_alloc(&pool,
  n)` on a local pool working.
* **The caller's region is a named lifetime.** A `region` result with no
  region open in the function is a borrow with lifetime `region` from
  outside the function, not "no loans" (which acted like `'static`).
  Since lifetimes aren't related, it can only leave as `region`.
* **A user's annotated redeclaration beats the libc table**, keeping only
  the behaviour annotations can't express, when they agree with it.
* **Fresh memory from the signature, not the name.** A `void *own`
  result from a call given no owner is fresh: `void *` holds nothing
  typed, and ownership guarantees nothing else can see it. Checked bodies
  can't return typed owners through `void *own`, so the rule stays honest.
  (A `void *mut(region)` result is a borrow and could point at anything,
  so it isn't fresh.)
* **`T *own *uninit` is out only**, the natural reading of `uninit` on an
  out-parameter, and a null `out` has nothing to set (Rust's
  `Option<&mut MaybeUninit<T>>`).
* **Status-correlated out-parameters stay a known gap** (since done:
  see "Status, clear and allocators" below): doing them
  soundly needs an annotation for the success value plus path facts that
  follow the status through variables (cgull's `call` returns the `state`
  its helper gave it), which is more machinery than the seven call sites
  justify; freeing on the failure path is a no-op and reads like dropping
  `None`.

No diagnostic on an earlier unit test, demo or bug variant changed except:
`p04` now expects all 99 conflicts (the error limit used to stop it at 19),
`null_borrow.c` line 55 reports both leaks (`q` and `p`; one was hidden by
the dedupe), `b07`'s message now says "the result of 'strchr'", and
`tests/unit/fnptr.c` renames a struct field called `drop` (the new macro;
its output is unchanged).

### Status, clear and allocators (the curl trial)

The second real-world trial, on curl's `lib/` (a 6.6k-line slice: dynbuf,
strparse, escape, urlapi, cookie, llist, curl_fopen; report
`lendle-on-curl.md`), found no curl bugs; its top asks were these three
features, now in (cases `tests/gaps/r00`-`r19`, `c09`; unit tests
`status.c`, `clear.c`, `alloc_like.c`):

* **Status-correlated effects**: `ok_if(K)` / `ok_unless(K)` on the
  function, `on_ok` / `on_err` on the parameter (see the table and
  "Status-correlated effects" under Rules). This fixes `c09` and the
  curl repros where a callee frees, takes or fills something only on one
  outcome (`curlx_dyn_add*`, `Curl_slist_add_nodup`, `curl_url_get`).
* **`T *clear p`**, distinct from `drop`: the struct stays valid, with
  NULL fields. Planted bug M5 (`curlx_dyn_take` forgetting `s->bufr =
  NULL`) is now caught.
* **Allocator attributes** (`alloc_like`, `zalloc_like`, `realloc_like`,
  `dealloc_like`): curl's debug allocator no longer has to be mapped back
  to libc for the checker. With them, `realloc`'s failure path is modelled
  for libc and wrappers alike; `memmove` may overlap; `memset(p, 0, n)`
  re-initialises a dropped struct.

Design calls (the most Rust-like reasonable option each time):

* **Outcome on the function, effect on the parameter.** Rust puts the
  success value in `Result<T, E>`; C returns it through a pointer, so the
  parameter says which outcome carries its effect and the function says
  how to read the outcome. A pointer result needs no `ok_if` (non-NULL is
  success, Rust's `Option`); a `bool` is normalised.
* **On failure an out-parameter is as it was or NULL**, not "filled":
  failure gives you nothing, as `Err` carries no `T`. Callers that ignore
  the status initialise with `= NULL`. Freeing a never-filled `on_ok`
  out-parameter on the failure path is an error (use of uninitialized),
  like using a moved-from `Option`.
* **A status is followed through locals, not inferred.** Branches on the
  result, a local holding it, `?:` and `&&`/`||` are understood; anything
  else makes the outcome unknown and both outcomes' effects apply, which
  errs towards errors, never silence.
* **`clear` is `mem::take`, `drop` is `drop_in_place`.** Separate
  annotations, because a cleared struct can be used again through the
  same borrow and a dropped one can't.
* **Allocator attributes name behaviour, not the function.** A wrapper
  says it *is* `malloc`; lendle does not guess from names, and the extra
  arguments (`__FILE__`, `__LINE__`) are just values.
* **`p = realloc(p, n)` is an error.** It leaks `p` when realloc fails;
  the fix is a temporary, which is what Rust's `Vec` does internally.
* **An enum `switch` `default` that leaves one enumerator is that case**
  (Rust's exhaustive `match`).

Re-running both trials (local commits on the `lendle-trial` branches,
not pushed):

| curl | before | after |
|---|---|---|
| unannotated `lib/` (194 files), errors / unique | 40,968 / 3,191 | 40,961 / 3,184; with the 5 allocator attributes only: 39,959 / 2,913 (the 536 `__FILE__` borrow errors gone) |
| annotated tree, whole `lib/`, errors / unique / in-file | 37,653 / 2,908 / 2,536 (libc mapping) | 37,188 / 2,829 / 2,459 (no mapping) |
| annotated slice | 0 | 0 |
| annotations | 210, 32 per KLOC | 292, 42 per KLOC (slist added: 6.9k lines) |
| non-annotation lines changed | 285 | 226 |
| `unsafe` sites (lines inside) | 22 (129), plus `llist` | 15 (81), plus `llist` |
| planted bugs caught | 12 / 14 | 13 / 14 (M7 is behind an `unsafe` function) |
| tests (cookie, unit, URL, torture) | all pass | all pass |

About 20 workaround frees went (`if(curlx_dyn_add(&b, x)) { curlx_free(...);`
after a callee that already freed, "NULL when result is set"), as did
`unsafe` around dynbuf's realloc, clear and memmove, `curl_url_get`'s
`BAD_HANDLE` path and the whole of `cookie_list`. Annotations went up
because the contracts are now written down (25 `ok_if`, 21 `clear`, 15
`on_err`, 10 `on_ok`; prototype and definition each count).

| cgull | before | after |
|---|---|---|
| unannotated, errors (unique) | 384 (210) | 384 (210) |
| annotated | 0 | 0 |
| annotations | 224, 54 per KLOC | 229, 55 per KLOC |
| `unsafe` sites (lines inside) | 11 (32) | 11 (32) |
| planted bugs caught | 9 / 10 | 9 / 10, and 2 / 2 new status ones |
| `npm test` | 90 / 90 | 90 / 90 |

In cgull, `call` and `call_keep` got `ok_if(CALL_DONE)` and an `on_ok`
out-parameter, four no-op `xfree(data)` workarounds went, and five callers
that ignore the status gained `= NULL`. The new realloc rule flagged
`grow()`'s `p = realloc(p, n)` (harmless there: it aborts on failure).

`make bench` before and after (homelab2, same session):

| case | before | after | clang -fsyntax-only |
|---|---|---|---|
| many:500 | 0.53s | 0.53s | 0.35s |
| straight:1600 | 0.28s | 0.29s | 0.15s |
| straight:6400 | 1.11s | 1.14s | 0.57s |
| loop:1600 | 0.28s | 0.28s | 0.15s |
| loop:6400 | 1.11s | 1.14s | 0.55s |
| switch:1600 | 0.29s | 0.30s | 0.16s |
| switch:6400 | 1.20s | 1.22s | 0.59s |
| wide:400 | 0.16s | 0.16s | 0.04s |
| wide:1600 | 2.01s | 2.04s | 0.09s |

No diagnostic on an earlier unit test, demo or bug variant changed except
the edited tests: `tests/unit/array_params.c` renames a function called
`clear` (the new macro), and `tests/gaps/c08` now uses a temporary for
`realloc` (`p = realloc(p, n)` is an error of its own now).

Next steps: known-NULL facts from the code rather than tests (after
`dyn_init(&d)`, `d.bufr` is NULL: curl's last "nothing added yet" frees,
curl repro `r02`); the context-object pattern `f(data, data->x)` behind ~800 curl
baseline errors; `c ? f(&b) : 0`; out-parameters that are always nulled
on failure (cgull's `call`, which could drop the `= NULL`s);
`T *own *mut` in/out parameters with `on_ok` (urlapi's `encode_sep`).

### Regions as an implicit lifetime (gap c12)

`c12` was a soundness hole found while fixing `c02`/`c03`: a `region`
borrow read out of a parameter's struct carried no loans at all, so it
could be kept in a `'static` place. The same gap forced cgull to wrap the
JSON getters and D1's `find_cell` in `unsafe` (they return `j->items[i]`
and `&r->cells[...]` as `mut(region)`). The fix treats `region` as an
implicit lifetime parameter of every function (see "Regions" and the two
bullets after it under Rules; unit test `region_param.c`).

Design calls (the most Rust-like option each time):

* **One implicit `'r` per function, with a placeholder loan per
  parameter** whose struct reaches a `region` field (directly, in a member,
  or through a pointer), next to the base-region loan `c03` introduced for
  `region` results with no region open. They are all "the function's
  `region`", which outlives the call.
* **Implied bounds, not declared ones.** `'r` outlives a parameter's
  lifetime exactly when that parameter's struct reaches `region` memory,
  as `&'a T<'r>` gives Rust `'r: 'a`. Nothing to write; returning
  `p->name` under `p`'s elided lifetime keeps working.
* **The callee's `'r` is the caller's current region** (innermost open,
  else its own), consistent with `c03`'s base-region loan. Memory that
  came from an outer region but is passed while an inner one is open is
  then treated as inner: Rust's variance would do the same (a longer
  region coerces to the shorter one), so this can only be stricter, never
  unsound.
* **Region memory is shared, also when `mut`.** Reading a `mut(region)`
  pointer out of a borrowed struct copies it with the region's lifetime
  instead of reborrowing the struct (the cgull trial had called the
  reborrow "Rust-faithful" and used `unsafe`). Region loans were never
  exclusive in Lendle (two allocations in a region can alias), so this
  matches the model: the closest Rust is an arena of `Cell`s.
* **Inner regions are shorter than `'r`.** Their memory can't go where the
  caller can see it, even before the release, because the caller would
  get it after the release. Local structs may hold it.
* **Annotated globals are caller-visible places**: a `ref(static)` global
  needs `'static`, a `ref(region)` one (cgull's `last_error`) takes the
  function's `region` but not an inner region. This was needed for the
  `c12` case itself, whose `saved = p->name` went through the unchecked
  global store path.

cgull re-trial (local commit `591bb4b` on `lendle-trial`, not pushed;
counted as before):

| | before (`e5d38e6`) | after |
|---|---|---|
| annotated diagnostics | 0 | 0 (8 files, wasm and host) |
| annotations | 229 (55 per KLOC) | 231 (56 per KLOC) |
| `unsafe` sites (lines inside) | 11 (31) | 7 (27) |
| planted bugs caught | 11 / 12 | 11 / 12, and 3 / 3 new ones in the de-`unsafe`d functions |
| `npm test` | 90 / 90 | 90 / 90 |

The four `unsafe` blocks in `find_cell`, `cg_json_at`, `cg_json_get` and
`cg_json_path` are gone. `cg_json_path` returns its argument, so its
parameter became `CG_REGION_MUT` (Rust needs `j: &'r` there too); that is
the two extra annotations. The remaining seven are the region list in
`cg_release`, `keep()` (Rust's `Box::leak`), two `xfree` of region
strings, the maybe-owned buffer (`c10`), `sbrk`, and the fixture's region
left open (`c11`). (Earlier reports counted the lines inside as 32 for
the same 11 sites.) The planted bugs: the old miss is still inside
`unsafe`; the new ones are `cg_json_at` returning its parent,
`find_cell` returning a stack copy, and `cg_json_get` caching the hit in
a `ref(static)` static.

The curl slice (local `eaeecde`) gives byte-identical output with the old
and new binary, 0 diagnostics in the slice, 13 / 14 planted bugs.

No earlier test, demo or bug variant changed output except `c12` itself.
`make bench` is unchanged except `wide:1600`, 2.03 s to 2.08 s (+2%,
consistent). Its profile grows only in join/copy/compare, code this change
doesn't touch, on an input without structs; built with
`-falign-functions=64 -falign-loops=64` the two binaries differ by under
1% (2.04 s vs 2.06 s), so it is mostly code alignment.

Still open: `c11` (a region left open on purpose needs a "maybe open"
mark whose memory joins the enclosing region; it didn't fall out of this
work) and the new `c13` (borrowed out-parameters, since fixed: next
section).

### Borrows through out-parameters (gap c13)

`c13` was found while fixing `c12`: `get(&s, buf)` with `void get(const
char *ref(a) *out, const char *ref(a) src)` gave `s` no loans, so
`free(buf); use(s)` passed. Probing showed the hole was wider: inside
the callee, `*out = x` with `x` of another named lifetime wasn't checked
either (only locals, `'static` and `region` destinations were), and a
result read out of `*pp` borrowed `pp`'s variable but not what it
pointed to. The fix gives a `T **` parameter the lifetime of the pointer
it points to as an input of its own, like `out: &mut &'a T` in Rust (see
"Borrows through out-parameters" under Rules; unit test
`out_borrow.c`).

Design calls (the most Rust-like option each time):

* **Elision is Rust's**: an unannotated `T **` (in checked code) gets a
  fresh lifetime for its pointee, never one borrowed from another input.
  The alternative, tying `*out` to the one other borrowed input, would
  have bound curl's `curlx_str_number(const char **linep, curl_off_t
  *nump, ...)`'s `*linep` to `nump`. The fresh lifetime counts as an
  input for the result's elision, so `char *f(char **pp, ...)` with
  another pointer input needs `lifetimes(a)` (the error says why).
* **Callee**: `*out = x` (and `out[k]`, an alias of `out`, `(*out)->p`,
  passing `out` on) needs `x` to outlive `a`; a mismatch is the new
  "borrow stored through an out-parameter has lifetime 'b' but the
  pointer it points to has lifetime 'a'". Reading `*out` gives `a`'s
  placeholder loan, so returning it needs `a` too.
* **Caller, weak update**: the pointer passed borrows the arguments under
  `a` on top of its old loans, because a plain out-parameter may be left
  alone (Rust's `&mut &'a T` doesn't promise a write either). What the
  pointer held comes in as an input under `a` as well.
* **`*uninit` is a strong update**: the callee must set `*out` on every
  path (the `c06` rule for owners, now also for borrows), so the old
  loans go and `&s` is a definition, not a use (a loop that frees each
  turn's buffer works). With `on_ok`/`on_err`, a write on one outcome
  only leaves "old loans or new loans", resolved when the status is
  tested; in the callee, setting it on the other outcome is an error.
* **`ref(static)`** pointees need `'static` values; **`ref(region)`**
  ones take the caller's current region, as region results do since
  `c12`.
* **Structs**: a `T **` to a struct with lifetimes gives the struct's
  lifetime arguments to the parameter, so `struct LT(view, a) *own
  *uninit out` and `(*out)->p = s` are checked. Passing a struct the
  caller can see (a parameter, a global, `*p`) to a callee that may store
  a borrow into it is now checked like a store (it wasn't before, for
  any struct). Two helpers in the core took their context mutably next
  to an `'r` input and were flagged; they only read it, so they now take
  `const` (the self-check stays at 0 diagnostics, 2 `unsafe` blocks).
* **One level**: `T *ref(a) *ref(b) *ppp` tracks `b`. Deeper levels need
  lifetimes of lifetimes, which no trial has asked for.
* **libc**: `strtol`'s `endptr` borrows only `nptr` and is always set
  (a strong update; this also fixed a false positive where `&end` in a
  loop kept the previous turn's buffer). `strtok_r`'s `saveptr` and
  `strsep`'s `*stringp` borrow the string (weak), and their results
  borrow the string, not the delimiters.

Re-trials, counted as before (both local commits, not pushed):

| | cgull (`591bb4b`) before | after | curl slice (`eaeecde`) before | after (`db3520c`) |
|---|---|---|---|---|
| diagnostics | 0 | 0 (8 files, wasm and host) | 0 | 3 → 0 |
| annotations | 231 | 231 | 292 | 301 |
| `unsafe` sites (lines) | 7 (27) | 7 (27) | 15 (81) | 15 (81) |
| planted bugs | 14 / 15 | 14 / 15, and 2 / 2 new (0 / 2 before) | 13 / 14 | 13 / 14, and 2 / 2 new (0 / 2 before) |
| tests | `npm test` 90 / 90 | 90 / 90 | cookies 68 / 68, unit 85 / 85, URL 12 / 12 | same |

* **curl**: the three new diagnostics were all in `urlapi.c` and all
  needed annotations, not bugs: `parse_file` (declaration and
  definition) stores `*pathp = path` with `path` pointing into `url`,
  and `parse_scheme` stores `*hostpp` into `url`, through unannotated
  `const char **`. Before, the callers' pointers carried no loans of
  `url` (a soundness gap; `url` happens to outlive them). Fixed with
  `lifetimes(a)` and `ref(a)` on `url` and the out-parameter (9
  annotations). The new planted bugs: `parse_scheme` pointing `*hostpp`
  at its scheme buffer, and a caller freeing a `strdup`ed URL while
  `hostp` points into it. `slist.c`, partly annotated and outside the
  clean slice, gets one more error, in unannotated `Curl_slist_add`
  (`*plist = sl`, which really wants `struct curl_slist *own *plist`).
* **cgull** needed no change. Its first run gave 28 errors from the new
  struct check (`jfail(j, ...)` brought `j`'s own `region` placeholder
  along), so region loans are left out of that check: region memory
  going into caller-visible structs is checked by the region rules
  already. The new planted bugs: a fixture topic from
  `cg_message(&topic)` used after `cg_release`, and a JSON key from
  `jstring(j, &key)` kept past a release.

Earlier tests changed only where intended: `c13` flipped to
expect-error, `f06`, `h37` and `out_escape.c` (which stored another
parameter's borrow through an unannotated `T **`, now an error under
the elision rule) name the lifetime, and `redecl_header` catches a
pointee-lifetime mismatch. `make bench` is flat (largest change
`loop:6400` 1.14 s to 1.17 s; `wide:1600` 2.08 s to 2.09 s).

### The restructure (round 3)

The third review against Rust (32 cases, `tests/gaps/README.md`) found
holes almost only in features added since round 2. Each annotation had
been wired into each context by hand: the call site but not the
definition's body, struct fields but not array elements, returns but not
struct arguments. So the feature x context matrix had holes that hunts
kept finding. The fix was a restructure, not 32 patches (`docs/core.md`):

* **One contract per function.** The declarations are merged slot by slot
  into one `struct sig`, which calls apply and the body is held to:
  preconditions at entry, postconditions per outcome at each return, and
  what an owned result's memory is (`ret_mem`: fresh, zeroed). Prototype
  annotations now bind the body (`h47`), and allocator attributes are
  checked in it (`h50`).
* **A few primitives on every kind of place.** Each parameter's
  annotations lower to a `struct effect` (self, pre, post on success and
  on failure). Calls apply it with one set of operations (`arg_effect`:
  contents, check, set, weak update), whether the argument names a local,
  a field, a nested field, an element, a global, an out-parameter or
  `c ? &a : &b`.
* **The matrix** (`tools/matrix.py`, 147 cells, 29 Rust twins that agree
  with rustc) checks each primitive in each context. Building it turned
  up a hole and two false positives. The hole: a local stored into a
  `ref(static)` global wasn't checked, because the store made no loan.
  The false positives: one after a drop through `c ? &a : &b` (the
  analysis pruned a NULL entry of a variable whose address was taken),
  and `n < 0` as a status test (`f10`). All three are fixed. 9 cells are
  known gaps (globals and array elements, both listed below).

Round 3: 27 of 32 fixed. `h57` and `h59` stay known gaps, `k08` a known
false positive (by design), and `d03`/`d04` by design. Each file says
why. The cgull re-trial found a crash and 61 false positives in the
first build (the first `h43` rule, and per-variable inner loans mixing a
struct's fields), all fixed before landing. After: cgull 0 diagnostics,
7 unsafe sites, 14/15 planted bugs caught. The curl slice is unchanged:
0 diagnostics, 15 unsafe sites, 15/16 caught. `make bench` is within
noise of ee8b6a2. `p05` (region loop 750) went from over 120 s to 2.6 s.

### Fail closed (round 4)

The fourth review against Rust (22 cases, `tests/gaps/README.md`) found
that single funnels failed open: a place lendle couldn't name (a call's
result, `c ? &a : &b`, an alias of an alias), a type it couldn't read
(`__auto_type`, `typeof`, `_Atomic`), a status it couldn't evaluate
(`ok_if(NULL)`) or a function pointer it couldn't identify was skipped
without a word. The fix is a principle (`docs/core.md`, "Fail closed"):

* **What lendle can't name is an error**, with a stable tag:
  `[untracked-place]`, `[untracked-effect]`, `[untracked-type]`,
  `[untracked-fnptr]`, `[annotation-arg]`, `[repointed-param]` (a
  parameter with an exit obligation that the body points elsewhere) and
  `[nesting-depth]`. `tests/unit/fail_closed.c` has one of each.
* **What it can name, it names the same way however it is spelled**:
  `(x)`, `*&x`, `(&x)->f`, `(&x)[0]`, `&*p`, exact alias chains
  (`p = &v; q = p; q->s` is `v.s`), every function pointer conversion,
  an argument by array decay, and value sources (an assignment as a
  value or a null test, a statement expression, `alloca`, a `cleanup`
  attribute).
* **False positives** fixed on the way: a status local joined at a
  cleanup label (`rc = -1; ... out: return rc;`) is checked per outcome
  through a pseudo site for the function's own test (`f18`); correct
  uses of arrays of owners are accepted (`f19`, their elements are
  untracked, as listed below); an arena may be kept in a local or a
  local context struct (`f21`); `if (!(p = malloc(n)))` and statement
  expressions (`f17`, `f20`).
* **The matrix** grew from 147 to 292 cells (29 to 39 Rust twins, all
  agreeing with rustc) with generic dimensions: place spelling, how a
  place is reached, type spelling and value source, and rows for
  function pointer contracts, re-pointed parameters, `cleanup`, status
  spellings, the arena rule and arrays of owners. 15 cells are known
  gaps (6 globals, 9 array elements). It found one new limit: a pointer
  kept in a table or a struct field isn't followed as an alias, which 8
  cells carry as known false positives.
* **Perf**: `p06` (6000 redeclarations of one function) took over 120 s
  because the contract was merged per declaration; merging once per
  canonical declaration makes it 1.5 s.

Round 4: 19 of 22 fixed. Open, with markers and reasons in the files:
`h60` (h), a drop through a pointer kept in a table (the alias limit
above); `h67`'s caller side (an owner passed in `...` is only lent as
far as the caller knows); and `h64` (d), a follow-on leak after a refused
free (a known false positive). Fail closed cost nothing on the trials:
none of the new tags fired. cgull: 0 diagnostics, 7 unsafe sites, 14/15
planted bugs caught, its tests 90/90. The curl slice: 0 diagnostics, 15
unsafe sites, 15/16 caught. `make bench` is within noise of 5c75a76, and
an ASan build is clean over the tests.

### Pointers kept in fields and elements (round 4 follow-up)

A pointer stored in a struct field or an array element is followed like
a local borrow (`docs/core.md`, "Pointers kept in fields and
elements"). After `w.h = &v` (or `struct hold w = {&v}`, `t[0] = &v`, a
copy of such a struct), `w.h->s` *is* `v.s`: a free, move, drop or
`on_ok` take through either name is seen through the other, the
original's own rules apply (no "moved out of a borrowed struct" on the
holder, no false leak of `v.s`), and a local's address or region memory
stored through a holder of the caller's struct is caught. The rule is in
the alias machinery, so every primitive gets it at once:

* The alias map is keyed by **place**, not variable. A key is the place
  the store names after following exact aliases (`pw->h = &u` with `pw =
  &w` is `w.h`), and only a place that is one storage location: every
  pointer on its path owned, or a parameter the body hasn't pointed
  elsewhere. A store through any other pointer forgets every entry of
  that shape (the same field, or any element).
* An element of an array of more than one stands for all of them: its
  entry only grows (`{&a, &b}` is "a or b"). A drop through it moves both
  (`h60` (h) is now caught where the moved field is used); a free through
  "a or b" stays on the path as written with the obligation to put it
  back, as for a local borrow that may point to either.
* What may change a pointer makes it unknown again: a callee given the
  holder or the field (or, since round 5, anything that reaches it),
  `memset`/`memcpy`, an out-parameter, a store
  through a global or an unnamed pointer, a struct copy into an
  imprecise place. A field not known on one side of a join is unknown
  after it. Union members aren't followed.
* Loans stored through such an alias into what a variable holds leave out
  that variable's own loans (an array of pointers keeps its elements'
  loans in one set with what is stored through them; without this the
  self-check's `join_into` made `into` borrow itself).

Also in this round:

* **`h67` caller side**: an owner passed in the `...` of a function that
  isn't known to only lend it is `[untracked-effect]`. libc and functions
  with a printf- or scanf-style `format` attribute lend (a scanf-style one
  now writes through its arguments, like libc's scanf); the caller's
  variable is unknown afterwards, so nothing follows on.
* **Reborrows through a shared field**: `&t->pa[i]` with `pa` a `ref(a)`
  field lives as long as `pa`, not as long as `t` (Rust: a shared
  reference is Copy). The self-check's `&F->sigs[i]` workaround is gone.
* **`[untracked-type]`** has no C test because no C spelling reaches it:
  every kind of type sugar clang 20 produces for C is peeled
  (`tests/unit/type_sugar.c` shows the newer ones are read).

The matrix grew from 292 to 372 cells (39 to 44 Rust twins, all agreeing
with rustc): `held_*` crosses nine ways of keeping a pointer (field
initializer or assignment, nested member, a one-element table, a table
in a field, a struct copy, through an alias of the holder, a heap holder)
with use after free, double free, use after move, overwrite, leak, drop,
borrow, status, escape and region; plus `variadic_owner` and
`reborrow_shared`. The 8 known false positives are gone; the 15 known gaps
(globals, elements of arrays of owners) remain. Trials: no new
diagnostics on cgull (0, 7 unsafe sites, 14/15 + 2/2 planted bugs) or the
curl slice (0, 15 unsafe sites, 15/16); over curl's unannotated `lib/`
the error count went from 37332 to 37330. `make bench` is within noise
of df266f5, and an ASan build is clean over the tests.

### Round 5: elements, duties, callees, variadics

The fifth review (2026-12-21, report `lendle-rust-gaps-5.md`, 15 cases
at 39e3134) found that the alias round's precision had edges: elements
reached through a pointer, a put-back duty whose holder was owned or
passed by value, callees that reach a holder some other way, borrows
through `...`, and a few spellings with no contract. All 15 are in
`tests/gaps` now; 13 are fixed, `h73` is partly fixed and `f26` is open.

* **Elements of many** (`h73`, `f22`): a pointer the function uses as an
  array points to one summary place for all its elements (`p[]` in
  messages), with weak, index-insensitive updates, as Rust treats a
  slice: push, swap-remove, the destructor loop and clear are clean; the
  put-back duty, moving out from behind a shared pointer and freeing a
  block none of whose owners were released are still errors; an
  `uninit`/`drop`/`clear` parameter that is indexed is
  `[repointed-param]` (`docs/core.md`, "Elements of many"). `h73` (a) and
  (d), a slot freed and another refilled, stay known gaps by design.
* **The put-back duty follows the holder** (`h72`, `f23`): a take through
  a borrowed pointer under an owned or by-value holder must be put back
  before the holder is freed, returned or leaves; a take tested NULL
  took nothing (a pop or drain is clean).
* **Calls forget what they can reach** (`h74`): any call (not to libc)
  forgets the field and element alias entries it could reach and write
  through its arguments' types, by any route (a context struct, `**`, a
  table, `void *`, a slot's address). **Inexact stores fail closed**
  (`k10`): a borrow stored through a list cursor, a call's result, `c ?
  x : &tmp`, a holder in a table or a `void *` context, into memory that
  may be the caller's, can't be a local's address or region memory.
* **Borrows through `...`** (`h75`): a `va_arg` pointer is borrowed for
  the call only (it can't be kept, returned or stored where the caller
  sees it); a checked variadic function's non-const pointer arguments are
  lent mutably; a by-value struct with owners there is
  `[untracked-effect]`.
* **No contract, no silence**: `__atomic_*` builtins on a pointer
  (`h76`) are `[untracked-effect]`; a function pointer type converted to
  one of another shape (`b15`, the `void (*)(void)` carrier) is
  `[untracked-fnptr]`.
* **Smaller fixes**: alias steps compose (`k11`, `pw->h->s` through a
  holder of either of two structs); memcpy, strcpy and kin return their
  first argument (`f24`); a struct copied out of a shared borrow is a
  bitwise copy whose owned fields must be given values (`f25`); a field's
  lifetime is read through its holder's type (`struct LT(hold, static)
  *x = mystery(); x->h = &local` is an error).
* **Performance**: `p07` (a chain 300 deep) 22 s to 1.3 s; `p08` (3200
  borrowed fields through an either-holder) 33 s to 5 s.

Open: `f26` (swapping two `mut(a)` fields through a borrowed holder)
needs a "moved out" state for borrow fields, the same missing state as
`h57`. The matrix grew from 372 to 387 cells (`heap_element_*`,
`duty_holder`, `callee_route`; 44 to 49 Rust twins, all agreeing with
rustc). Trials: no new diagnostics on cgull (0, 7 unsafe sites, 14/15 +
2/2 planted bugs) or the curl slice (0, 15 unsafe sites, 15/16); over
curl's unannotated `lib/` the error count went from 37330 to 37324.

### A third trial

The third real-world trial (2026-12-21) ran lendle over the data
structures of a large C codebase, annotated on a local branch only.

The fixes (30 false positives in the annotated tree, cases `r20`-`r23`):

* **Read-only locals are shared borrows** (`r22`): an unannotated `T *`
  local that nothing writes through, passes to a mutable parameter,
  stores or returns (nor any copy of it) is `ref`, as Rust would write
  `&*s`. A trim function's three cursors into one string and a buffer reader's
  cursors were "mutable more than once". A write, a mutable call or a
  store through any copy still makes it mutable, and a shared cursor
  live across a write to its source is still an error.
* **A place behind a shared borrow is shared** (`r21`): `&p[i]`,
  `&p->f`, and `*pp` / `pp[i]` of a `T *ref(a) *pp`.
* **Elided struct lifetime arguments aren't an annotation** (`r23`): a
  plain definition `void f(struct ent *e)` no longer overrides the
  header's `LT(ent, a)`.
* **An unannotated redeclaration of a libc function is still libc**
  (`r20`), even before the system header (a project header that
  deprecates `strcpy`); `malloc_usable_size` only reads its argument.

Re-trials unchanged: cgull 0 diagnostics, 7 unsafe sites, 14/15 + 2/2;
the curl slice 0, 15/16; curl's unannotated `lib/` 10 errors fewer (all
`sa->sa_family` and `data` reads through read-only locals), none new.

### Borrows tied to a parameter or the result

The third trial's top ask was a packed buffer's API: `p = bk_next(bk, p)` and
`bk = bk_insert(bk, ..., p, ..., &p)` pass a buffer with a cursor into
it, and the insert returns the buffer (maybe moved) and a cursor into
the new one. `ref(p)` / `mut(p)` now name a parameter as what a borrow
points into, also an `own` one, and `ref(return)` on an out-parameter's
pointee (or `ref(p, return)` for an in/out cursor) names the result. It
is sugar over lifetimes, resolved when the contract is built, so calls
and bodies use it alike (`docs/core.md`, "Borrows tied to a parameter or
the result"). At a call, cursors tied to an `own` argument go in with
it; any other borrow of the buffer, or the old cursor used afterwards,
is an error, and the result must be assigned or returned. In the body,
a tied parameter starts as a borrow of what it is tied to, and every
`ref(return)` out-parameter must point into the buffer returned at each
return. A shared tie also lets a struct and its field into one call
(the context object, `f(d, d->x)`, stays an error otherwise, and with a
`mut` tie). What can't be said is an error in the declaration
(`[annotation-arg]`), including ties in function pointer types.
Read-only locals got two refinements on the way: `&p` given to a
`T *ref(a) *` parameter, and a pointer-free value given to `printf`
(`*p`), no longer make `p` mutable.

Tests: `tests/unit/ref_param.c`, gap cases `r24`-`r26`, and 37 matrix
cells (`tie_*`, 6 with Rust twins). make test 727 passed; ASan and
UBSan clean; bench flat.

### Raw pointers

The third trial's first ask was doubly linked lists: its two list
files were trusted, because a node's back link is neither an
owner nor a borrow. `T *raw p` is Rust's raw pointer for C: no
ownership, no loan, free to make, copy and store, and `unsafe` to read
through or to make an owner or a borrow of (`[raw-deref]`). A local
given a raw value is raw. What a raw pointer reaches has no state and
no duties. A raw parameter lends and moves nothing, so a function can
take a node next to its list and unlink and free it, which no contract
could say before (`list_del`); it takes the node from the link that
owns it. `unsafe` now also goes before one statement, and a declaration
made so is the step back to checked code: `unsafe struct node *mut(_) n
= r;` is a borrow whose owned fields are checked as a borrowed
parameter's are (`docs/core.md`, "Raw pointers").

The ownership model for a doubly linked list: the forward chain owns
(`head`, `next`), the back links (`prev`, `tail`), iterators and handles
are raw. Tests: `tests/unit/raw.c`, gap cases `r27`-`r30`, and 70
matrix cells (`raw_*`, 18 with Rust twins). make test 802 passed; ASan
and UBSan clean; bench flat.

### Raw pointers, round 6 (0.1.1)

A review of the raw rule found it held where a raw pointer is spelled as
one and nowhere else. A pointer to a raw slot (`&l->tail`) passed for a
`T **` or a `T *own *`; an integer or an `_Atomic` laundered the raw
kind away; a borrow made of a place behind a raw pointer had no checks;
`ref(p)` could tie to a raw parameter. All of these are `[raw-deref]` or
`[annotation-arg]` errors now. The unsafe statement permits only what
unsafe is for (raw use and untracked places) instead of every error in
the statement, `unsafe` works inside a macro body, `(T *raw)owner` is
`Box::into_raw`, and the front end finds unsafe marks by binary search
(16000 marks: over 120 s before, under 1 s now). Three older false
positives went too: the null-guarded constructor, a take from a walked
slot, and unnamed bit-fields. Tests: gap cases `h77`-`h83`, `b16`-`b18`,
`k12`, `k13`, `f27`-`f30`, `p09`, `d05`, `d06`, and 26 matrix cells.
make test 847 passed; ASan and UBSan clean; bench flat.

### Slice types and bounds

Lendle didn't look at indexing at all, and a buffer read past its end
(a length field trusted from the input, then `memcpy`) is the classic
memory bug. Proving bounds needs the length of every
pointer, which C doesn't carry. Slice types carry it: a struct names its
pointer and length fields (`slice(ptr, len)`), its own functions
(`slice_impl`) are trusted to compare the two, and everywhere else
indexing and pointer arithmetic are errors, as dereferencing a raw
pointer is. It is opt-in (`--bounds`, `#pragma lendle bounds`), so code
that doesn't ask for it is checked as before, and it adds no code: the
check is the getter's own, and inlined into a loop that already tests
`i < len` the compiler drops it. Constant indexes into arrays of a known
size are checked; variable ones are refused. A slice type's fields are
read-only outside its functions, so the length stays the pointer's.
Tests: `tests/unit/bounds*.c`, `slices.c`, `heartbleed.c` (the
two-byte-length echo is flagged; the slice version passes and aborts on
the bad record), `slice_annotations.c`, and 89 matrix cells (`bounds_*`,
3 with Rust twins). make test 960 passed.

### Bounds by default (0.2)

Bounds are now checked everywhere unless a file says `#pragma lendle
no_bounds` or the run says `--no-bounds` (`#pragma lendle bounds` keeps a
file checked under it; `--bounds` is accepted and does nothing). To make
that livable, two common shapes pass: `p - q`, which reads no memory,
and the counting loop over a fixed-size array, `for (i = 0; i < N; i++)
a[i]`. The front end proves the loop (constants at both ends, `i` a
local that nothing else can change: not written in the body, address
never taken, no label or `case` to jump in by, no wrap) and hands the
core the index's range; the core compares it with the array's size, as
it does a constant. Everything else is still refused. Slice fields stay
read-only outside their `slice_impl` functions, so the length the
getters check against stays true. Migrating the existing tests: 21 unit
files, 47 gap cases and 13 matrix cells test other rules with incidental
indexing and opt out with the pragma; the bounds tests moved to the new
default and gained `bounds_loops.c` and the flag and pragma cases; the
`strbuild` demo became a slice type, and the other text-walking demos
opt out; four core files opted out at first (see the next section).

### The core with bounds on (0.2)

`analyze.c`, `check.c`, `dump.c` and `sets.c` started 0.2 under `#pragma
lendle no_bounds`: they index the IR's arrays on nearly every line, with
counts that travelled beside the pointers. Now every IR table is a slice
type (`struct lendle_nodes { const struct lendle_node *v; uint32_t n; }
slice(v, n)`, the counts folded in; a switch's case values carry one per
successor), `core/slices.h` declares the core's own (`SLICE`, `SLICE_PTR`,
`VEC`, plus getters for the IR), and the four files dropped the pragma.
The test runner's allowance for them is gone. Every getter checks its
index and calls `slice_oob()`, which stops lendle with an internal error;
binary searches over the sorted vectors are their types' own functions.
No `unsafe` was added. Output is unchanged (the snapshot and every
matrix cell) but for the slice-annotation message, which now mentions
array fields, and the `wide` benchmark is about 3% slower.

Two rules turned out stricter than they needed to be, and are relaxed:

* **Implied bounds.** A getter returning a pointer to an element of a
  view, `const T *ref(a) get(const struct LT(view, r) *ref(a) v, size_t
  i)`, was refused: `&v->ptr[i]` has lifetime `r`, not `a`. A struct
  can't be borrowed for longer than what it borrows lives, so `'r: 'a`
  holds (Rust's implied bound): the return is accepted, and the caller's
  result carries the loans lent under `r` too. `tests/unit/implied_bounds.c`.
* **Array fields as the slice pointer.** `slice(buf, len)` may name a
  fixed-size array field or a flexible array member, so a bounded scratch
  buffer or a set allocated with its elements is a slice type with no
  separate pointer. `tests/unit/slice_fields.c`.

Two others are left as they are, worked around in the core:

* An index into a fixed-size array guarded by a test (`side < 2 ?
  a[side] : 0`) is refused; only constants and counting loops are
  proved. The core picks the field with a conditional instead.
* A counting loop over a slice's length (`for (i = 0; i < s->n; i++)
  s->v[i]`) is refused outside `slice_impl`; the getter is the way, and
  inlined it costs nothing.

### Calls lendle can't see (after 0.2.2)

The boundary to code lendle doesn't check failed open: a function
declared in a system header or an `unsafe(file)` file was taken to give
back every pointer when it returned. A buffer passed to curl's
`curl_easy_setopt(h, CURLOPT_POSTFIELDS, buf)` and freed before the
transfer, `setvbuf` given a local buffer, `putenv(s); free(s);` and
`pthread_create` given `&counter` all passed, and so did a
`curl_easy_escape` result leaked on an early return.

Now the contract says, per parameter, whether the callee may keep what
it is given (`docs/core.md`, "Calls lendle can't see"). A kept pointer
must be an owner, which moves in, or static data; anything else is
`[may-keep]`, with what it points to and the three ways out in the
message. The C library has a table of the functions that keep (built
from glibc's headers by tools/libc-names.py, which lists every C library
name, plus BSD and macOS extras), and gained the ownership of
`getaddrinfo`, `realpath(NULL)`, `popen`, `opendir` and the like. Other
libraries' unannotated functions may keep every pointer except a
pointer to `const` data with no pointers in it, `const void *`, a handle
(a pointer to a struct the header doesn't define, or to a `void`
typedef) and function pointers; a variadic without a `format`
attribute keeps what its `...` is given. An annotated redeclaration is
the programmer's claim about the function, and `#pragma lendle borrows
<header>` is the audited claim about a whole header. stubs/ has curl's
and zlib's, and `tests/stubs` checks them where the libraries are
installed.

The core needed no change: it calls only the C library. `k06` is fixed;
`m01`-`m05` are the new gap cases, three of them the fail-open
remainder listed under "What is not checked".

## What is not checked (honest limitations)

* **Intraprocedural only.** Callees are trusted to honour their
  signatures. Functions in system headers, `unsafe` functions and
  `unsafe(file)` files aren't checked at all. A trusted callee that
  isn't the C library's may keep what it is given, except a pointer to
  `const` data with no pointers in it, `const void *`, a handle, or a
  function pointer: a library that keeps one of those is missed until it
  is redeclared (`ref(static)`). A C library function is assumed to keep
  only what the built-in table says, and an unannotated library
  function's pointer result is taken as a borrow, so a buffer it
  allocates leaks unseen until the function is redeclared `own`. A
  library's function declared in the project's own code (a copied
  prototype, not its header) is checked code's declaration, whose
  pointers borrow (`docs/core.md`, "Calls lendle can't see").
* **Refused, not skipped.** What lendle can't name (an owner freed
  through storage a call returned, `c ? &a : &b`, a type spelling it
  can't read, a function pointer whose function it can't tell) is an
  error with a tag (`[untracked-place]`, `[untracked-effect]`,
  `[untracked-type]`, `[untracked-fnptr]`, `[annotation-arg]`,
  `[repointed-param]`, `[nesting-depth]`; `docs/core.md`, "Fail closed"),
  never a silently skipped check. Rewriting it as a plain place, or
  `unsafe`, is the way out.
* **One pointer level.** Ownership is tracked for the outermost pointer of
  each place. `char *own *own` (an array of owned strings) isn't tracked
  per element: its elements are one summary place with a weak state
  (`docs/core.md`, "Elements of many").
* **Index-insensitive.** `a[i]` and `a[j]` are the same place, so borrowing
  one element borrows the whole array. The element of a one-element array
  (`typedef struct sb sb_t[1]`) is tracked like a field. The elements of
  a larger array of owners (or of structs holding owners) have no
  ownership state: correct code is accepted (`f19`) and mistakes with
  them go unseen (`k05`, the matrix's element cells).
* **One loan set per variable for struct contents.** Fields are merged;
  only parameter loans are filtered by the field's lifetime. That can give
  false positives with several lifetimes on one struct inside one function.
* **No outlives relations between named lifetimes** (Rust's `'a: 'b`).
  Different names are unrelated, except where implied, as in Rust: a
  parameter `struct LT(view, r) *ref(a) v` gives `'r: 'a`, so a borrow of
  `r` read through `v` may be returned under `a` (a slice type's getter
  returning `&v->ptr[i]`), and the implicit `region` outlives the lifetime
  of a parameter whose struct reaches a `region` field (see Rules).
* **Writes into caller-visible memory are only partly checked.**
  `param->field = borrow`, `param->a.b = borrow` and `*param = struct
  value` are checked against the struct's lifetimes in the caller, also
  through an exact local alias of the parameter (`w = param; w->p = x`,
  `pp = &param->p; *pp = x`), and `*out = borrow` (an unannotated
  `*out`) can't point at locals. Through a pointer whose target isn't
  known exactly but holds a parameter's loan (a list cursor, a call's
  result, `void *ctx`), a local's address or region memory is refused,
  but the field lifetime is lost, so another parameter's borrow with the
  wrong lifetime isn't caught there. Paths through a second pointer
  (`param->a->b`) aren't checked, nor is the lifetime of what `*out`
  gets beyond that.
* **Status-correlated effects** follow one status per call site through
  locals, `?:` and `&&`/`||`, and at most 255 call sites per function:
  past that (and for a call through a function pointer) the effect only
  *may* have happened, which no test resolves, so the place can be
  neither used nor left (errors, never silence). A status stored in a struct field, passed through another
  function that doesn't forward it, or read through a pointer isn't
  followed. `c ? f(&b) : 0` (a call and a constant) isn't merged.
  Facts that only follow from the code, not a test, aren't known: after
  `dyn_init(&d)`, `d.bufr` isn't known to be NULL, so freeing it "just
  in case" on a path where nothing was added still has to be written.
* **Local struct values with owned fields** are leak-checked, including
  after the struct is passed by `mut` (its owned fields, nested ones
  included, are then assumed to be set). A destructor says so with `T
  *drop p`; it is called explicitly, as in C (there's no implicit drop at
  scope end). Heap-allocated `struct T *own` objects are fully checked,
  which is why the demos use them.
* **Bounds stop at the slice type.** A slice type's own functions are
  trusted, not checked (a getter that forgets to compare the index with
  the length isn't caught), and system functions that take a pointer and
  a length (`memcpy`, `fwrite`, `read`) aren't checked against the
  slice's length. A variable index into an array is refused rather than
  followed, except in a counting loop; `argv[i]` in `main` needs
  `unsafe` even under `i < argc`. Files with `#pragma lendle no_bounds`
  (and every file under `--no-bounds`) aren't checked for bounds at
  all.
* **Interior mutability** (`Cell`) can't be expressed; the arena in
  `core/arena.c` needs `unsafe` for it.
* **Globals are not tracked**, except that a store into a global
  annotated `ref(static)` or `ref(region)` is checked and a store into an
  owned global is a move (a use after free of a global, or a global
  borrowed while written, isn't caught: the matrix's six global cells).
* **Null tracking** only understands direct tests of a place (`p`, `!p`,
  `p == NULL`, through `&&`/`||` and `__builtin_expect`) and of a borrow
  holding an owner's exact value, not facts derived by other means.
* A **"may leak"** at a join is reported at the scope end, not on the
  offending path (e.g. at `out:` after a `goto`).
* After an error, the analysis continues as if the operation happened, so
  one bug can occasionally produce a second, related error. (The exception:
  lending a struct whose owned field is moved out or freed doesn't count as
  repairing the field, as in Rust, so a later `free` of it is a double free.)
* **The dataflow has an iteration limit**: 1000 plus 4 per variable, 2 per
  place and 1 per loan (places and loans counted as they appear), since a
  fact can take one step per sweep through each against a loop's
  direction. A function that doesn't settle within it gets "lendle gave up
  on 'f'" rather than a silent partial check; nothing in the tests or
  benchmarks comes near it (`p03`, 1100 rotating variables, settles).
* No unions (pointers in union members aren't followed as aliases),
  `setjmp`/`longjmp`, threads, or C++.
* **Known gaps from the Rust review** (`tests/gaps`, still `known-gap`):
  * `h05` (d): an unannotated function pointer returning a pointer with no
    pointer parameter is trusted (a declaration would get an elision
    error).
  * `h13` (b): `strchr(buf, c)` on a mutable buffer, written through while
    a shared view of `buf` is alive. The call only lends `buf` shared.
  * `h18` (b, c): a compound literal's lifetime isn't ended at its block,
    only at the function's end, so a pointer to one kept past its block
    isn't caught (returning it is).
  * `h21`: a backward `goto` over a declaration doesn't end the old
    variable's loans. In C the storage survives (it is re-initialized), so
    nothing dangles, but Rust would reject it.
  * `h22`: copies of a mutable borrow (a struct holding a `mut` field
    copied, `{&x, &x}`, `*pa` reborrowed twice). A `mut` field isn't moved
    by a struct copy the way an owned one is.
  * `h23`: laundering through integers or `memcpy` (`(uintptr_t)p`,
    `memcpy(&q, &p, sizeof p)`) loses the borrow or ownership.
  * `h24`: an array in a struct returned by value (`get_name(id).s`) lives
    only to the end of the full expression; a pointer to it is kept.
  * `k01` globals and statics, `k03` unions, `k04` `setjmp`, `k05` arrays
    of owners (and `k07`, a struct holding an array of structs with owned
    fields, copied), all listed above. (`k06`, trusted callees that
    keep pointers and resources lendle had no table for, is fixed.)
  * Calls lendle can't see: `m03`, a library function's result that the
    caller must free; `m04`, a library keeping a `const char *`; `m05`,
    a library function declared by a copied prototype. All listed
    above; a redeclaration says what the function does.
  * `b08` (c): a compound literal with an owned field
    (`show(&(struct str){strdup(s), n})`) leaks unseen: like `h18`, the
    literal's lifetime isn't ended at its block.
  * From the cgull trial (`c10`, `c11`): a pointer that owns its memory
    only sometimes (a small-buffer optimisation, Rust's `Cow`), and a
    region left open on purpose (it would need a mark that may stay
    open, whose memory then joins the enclosing region). These are rare
    enough for `unsafe`. (`c09`, a status that says whether an
    out-parameter was filled, is fixed with `ok_if` and `on_ok`; `c12`,
    a `region` borrow read out of a parameter's field, by the implicit
    `region` lifetime.)
  * Borrows through out-parameters (`c13`, fixed) follow one pointer
    level: `T *ref(a) *ref(b) *ppp` tracks `b`, not `a`. A plain
    out-parameter is a weak update, so `&s` passed in a loop keeps the
    last turn's loans too (as Rust does for `&mut &T`; use `*uninit`, or
    a pointer per iteration). Reading `*out` of an out-only borrow
    out-parameter before setting it isn't caught, `on_ok`/`on_err` refine
    the loans only for `*uninit` ones, and converting a function to a
    function pointer doesn't compare pointee lifetimes.
  * Pointers kept in fields and elements (round 4 follow-up) are
    followed only through places that name one storage location, and
    constant indexes aren't told apart: `t[0]` and `t[1]` of a table of
    two pointers share one entry ("either"), so a free through `t[0]`
    is put back through it rather than seen on the original. A write
    through a type-punned view of the holder (`((struct other *)&w)->x`)
    isn't seen as changing `w.h`.
  * Round 5: `h73` (a, d), one slot of a pointer used as an array
    freed and another refilled (summaries are index-insensitive by
    design), and `f26` (known-fp), swapping two `mut(a)` fields through
    a borrowed holder (`t = b->front; b->front = b->back; b->back = t`),
    which needs a "moved out" state for borrow fields (as `h57`).
  * Round 6: `k13`, a raw pointer laundered through an integer
    variable, `memcpy`, a union or an out-only raw slot the callee
    doesn't always fill, loses `raw` (as `h23` loses an owner). Making
    every integer turned into a pointer raw, as Rust does, would also
    flag `(void *)(intptr_t)fd` handed to a callback.
  * A nested call in the *condition* of a `?:` argument (`f(view(b),
    bump(b) ? 1 : 0)`) isn't seen as a later argument of `f`.
  * Writes through a pointer read out of an unannotated slot use every
    loan the slot's variable holds, so a table of pointers into two
    buffers counts as borrowing both (a possible false positive).
* Borrows tied to a parameter or the result (`ref(bk)`, `ref(return)`):
  * An in/out cursor (`ref(bk, return) *p`) must be reset (`*p = NULL`)
    before the buffer it points into is reallocated, then set again; the
    old cursor in `*p` keeps the old buffer borrowed otherwise.
  * A tie names the parameter as the declaration that supplies the slot
    spells it; a function pointer type has no names, so a function with
    ties can't be called through one.
  * A `mut(p)` tie is not exempt from "more than once" at a call: an
    owner and a mutable cursor into it can't be passed together.
* From the third trial, in order of payoff:
  * Ownership chosen at run time (a hash table's copy and free
    callbacks, a list's `free` field): an annotation can only say always or never.
  * Allocators that never return NULL (a wrapper that aborts on OOM): no
    `returns_nonnull`, so dead `if (p == NULL) return NULL;` paths are
    checked.
* **Raw pointers aren't checked.** What one points to is the code's
  word, as in Rust: a back link left at a freed node or a tail not
  updated isn't seen. A cursor kept apart from the buffer it points into
  (in an iterator, or passed by pointer next to the struct that owns the
  buffer) has to be raw, because a tie names a parameter, not a field
  path (`node->entry`). Printing one with `%p` is making a borrow of it
  (fail closed): cast it to `uintptr_t`.
* Lifetime names on *local* variable annotations are ignored. Locals are
  inferred; only their kind (`own`/`ref`/`mut`) matters.
* **Defaults are syntactic.** A `T *` parameter is a *mutable* borrow even
  if the function only reads through it, so callers can't hold another
  borrow of the same data across the call: add `const` (as Rust needs `&`
  rather than `&mut`). An unannotated local is `own` only when a call
  returning `own` is stored in it; `char *p = buf;` borrows `buf`, and a
  move from a variable or field needs `own` written out.
* **Several pointer parameters, one borrowed result** needs `lifetimes(a)`
  and `ref(a)`; there's no inference from the body (callers only see the
  signature, as in Rust).
* **Headers are checked once per translation unit**, so `lendle a.c b.c`
  reports an error in a shared header twice.
* **`#pragma lendle unsafe(file)`** is an unknown pragma to other
  compilers; with `-Wall` they warn unless given `-Wno-unknown-pragmas`
  (the `unsafe` macro itself vanishes cleanly).

## Migrating from `#pragma lendle checked`

Checking used to be opt-in per file. Now:

* Every file and every non-system header is checked. `#pragma lendle
  checked` does nothing; delete it.
* Code that isn't ready: put `#pragma lendle unsafe(file)` in it, or
  `unsafe` before the functions that need it. `unchecked { }` still works;
  spell it `unsafe { }`.
* Missing annotations are no longer errors (except on struct fields):
  `ref(_)` on `const T *` parameters, `mut(_)` on `T *` parameters,
  `ref`/`mut` on locals, `own` on locals that hold a `malloc` or other
  `own` result, and `ref(_)`/`mut(_)` on a result with one pointer input
  can all go. Keep `ref(_)` on a `T *` (non-const) parameter that is only
  read, or better, make it `const T *`.
* New errors to expect in code that used to be skipped: a pointer result
  with no pointer parameter or several, and fresh memory returned without
  `own`.
* Diagnostics that changed (every other output on the unit tests, demos
  and bug variants is the same, checked with `bench/snapshot.sh`; the
  demos' line numbers moved by one where the pragma line went):
  * `int *p = &x;` used to be "local pointer 'p' needs an ownership
    annotation"; it is now a borrow of `x`.
  * `char *bad_ret(void)` used to be "return type of 'bad_ret' is a pointer
    without an ownership annotation"; now "cannot infer what the pointer
    returned by 'bad_ret' points to: it has no pointer parameter to borrow
    from; write 'own' if the caller must free it, or 'ref(static)'".
  * Unannotated parameters ("pointer 'x' needs an ownership annotation"),
    globals and results with one pointer input are no longer errors.
  * The warning "no '#pragma lendle checked' in this translation unit;
    nothing checked" is gone; an `unsafe` that marks nothing gets a new
    warning.
  * libc's built-in signatures now apply only to declarations in system
    headers (a function of your own called `free` is no longer special).

## Layout

```
include/lendle.h        the annotation macros
include/lendle_ir.h          the IR shared by front end and core (plain C)
tool/main.cpp           command line, FrontendAction, compilation database
tool/Frontend.{h,cpp}   pragmas, CFG building, lowering to IR, diagnostics
tool/Annotations.*      reading annotations from types and decls
core/check.c            entry point: signatures, declaration checks, diags
core/analyze.c          per-function analysis: places, loans, dataflow
core/dump.c             --dump-ir
core/sets.c, core.h     loan sets, vectors, shared definitions
core/arena.{h,c}        the arena (the only unsafe code)
tests/run_tests.py      the test runner (make test)
bench/                  generators, timing table (make bench), snapshot.sh
tests/unit/*.c, *.h     unit tests with expect-error comments (headers, lendle-args: see Tests)
tests/gaps/*.c          the Rust-review cases, with known-gap markers that flip
tools/matrix.py         the primitive x context matrix generator (make matrix)
tools/libc-names.py     writes tool/LibcNames.inc, the C library's function names
stubs/                  redeclarations of common libraries' functions (curl, zlib)
tests/stubs/*.c         code using the stubs/ headers, run where the library is installed
docs/core.md            the contract and the primitives the core is built from
demos/<name>/           the demo programs and their run fixtures
site/                   the project page, a cgull program (site/README.md)
tools/wasm/             the WebAssembly build (README: WebAssembly build)
tools/pkg/              .deb/.rpm/FreeBSD packages, repository install check and the Homebrew formula (README: Release builds)
```

## License

BSD 3-Clause; see `LICENSE`.
