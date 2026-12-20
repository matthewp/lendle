# The core: one contract, a few primitives

Lendle used to grow a hole for most features it gained. A feature was
added to the side that needed it first, usually the caller, and the
callee's body was never held to it, or the other way round. A feature that
worked for locals didn't work for struct fields, array elements, globals
or out-parameters. This note describes what replaced that: every function
has **one contract**, used for its calls and for checking its body, and
the contract is made of **a few primitives** that act the same way on
every kind of place. `tools/matrix.py` checks that they do.

## The contract

`struct sig` (core/core.h) is a function's contract. `build_sig`
(core/check.c) builds it once per function from the IR's `lendle_sig`,
and both sides use that same object:

* **calls** (`call()` in core/analyze.c) apply it: what each argument
  must be before the call, what it is afterwards on each outcome, and
  what the result is;
* **the body** starts from it and is held to it: `entry_state` sets up
  the parameters from the preconditions, `check_post` / `exit_checks`
  check each return against the postconditions of the outcome that return
  is, and `return_stmt` checks what the result promises.

Nothing is on one side only. If a call relies on it, the body must
establish it; if the body is allowed something, calls must allow for it.

### Where it comes from

A function may be declared several times, for example in a header and in
its .c file. The front end (`slotType`, `contractAttrs` in
tool/Frontend.cpp) merges the declarations into one contract:

* **each slot** (the result, each parameter) comes from the definition if
  the definition annotates it, else from the first declaration that
  annotates it (one outside system headers first);
* **each attribute** (`ok_if` / `ok_unless`, `alloc_like` and the other
  allocator attributes) comes from the first declaration that writes it.

So a prototype in a header can carry the annotations while the definition
in the .c file stays plain, and the body is checked against them (h47).
A declaration that writes a slot or an attribute differently from the
contract is an error (`RedeclMismatch`). A declaration that only sees
part of it (another file's prototype) must say all of it.

### What it says

| Part | Calls rely on | The body is held to |
|---|---|---|
| parameter effects (`struct effect`, below) | `arg_effect`, `cond_effect` | `entry_state`, `check_post` |
| status: `ok_if(K)` / `ok_unless(K)` | `edge_outcome`, `refine_status` | `ret_outcome` classifies each return; POSIX reading of `ok_unless(K<0)` (`StatusConvention`) |
| result memory (`ret_mem`) | `res.fresh` / `res.zeroed` | `AllocFields`, `ZallocNotZero`, `VoidOwnFields` |
| result lifetime (`rlt`, `rilt`, `rargs`) | `byLt` | `check_return_loans` |
| region behaviour (`mark`, `release`, `region_global`, arena parameters) | region loop in `call()`, h56 check | `RegionArenaKept`; front end computes `region_global` |
| a status enum is closed | a switch default left one enumerator is that one | returning a non-enumerator is an error (h54) |

Function pointer conversions compare the same parts (`check_fnconv`):
ownership, effects, `on_ok`/`on_err`, and region behaviour (h46).

## The primitives

### Parameter effects

`lower_param` turns a parameter's annotations into a `struct effect`:

* `self[OK_SIDE]`, `self[ERR_SIDE]`: what happens to the argument
  itself. `TAKEN` for `own` (moved into the callee). `UNTOUCHED` on the
  side an `on_ok` / `on_err` effect skips, `NONE` for non-owners.
* `pre`: what the contents (the owned fields it reaches, or `*p` for an
  out-parameter) must be at the call. `VALID` (set or NULL), `EMPTY` (may
  be uninitialized, must hold no owner: `uninit`), or `NONE`.
* `post[OK_SIDE]`, `post[ERR_SIDE]`: what the contents are afterwards.
  `KEEP` (still the caller's, maybe replaced), `FILLED` (`uninit`,
  `T *own *out`), `RELEASED` (`drop`), `NULLED` (`clear`), `UNTOUCHED`
  (the skipped side of `on_ok`/`on_err`), or `NONE`.

| Annotation | self | pre | post (ok / err) |
|---|---|---|---|
| `T *own p` | TAKEN / TAKEN | VALID | — |
| `T *own on_ok p` | TAKEN / UNTOUCHED | VALID | — |
| `T *p` (mut) | — | VALID | KEEP / KEEP |
| `const T *p`, `ref` | — | VALID | NONE |
| `T *uninit p` | — | EMPTY | FILLED / FILLED |
| `T *uninit on_ok p` | — | EMPTY | FILLED / UNTOUCHED |
| `T *drop p` | — | VALID | RELEASED / RELEASED |
| `T *clear p` | — | VALID | NULLED / NULLED |
| `T *own *uninit out` | — | EMPTY | FILLED / FILLED |

A call applies an effect with `arg_effect`, through four operations
that work on **any place**:

* `contents_of`: the places an argument reaches. For `&x` that is x. For
  `p` it is `*p`. For `&s.f`, `&a[i]` or `&g` it is that place. For
  `c ? &a : &b` it is both.
* `contents_pre`: checks `pre` against what those places hold.
* `contents_post`: sets them to `post`.
* the weak update: when the argument can name more than one place
  (`c ? &a : &b`, an array element), each place ends as the join of
  before and after, never a strong overwrite.

`check_post` reads the same effect back at each return of the body, for
the outcome that return is: `FILLED` must be set, `UNTOUCHED` must be as
it came in (an `own` parameter too, and the owned fields it reaches:
h48), `RELEASED` must be freed, and `NULLED` must be NULL.

### Places

A place is a root (local, parameter, global) followed by projections
(`PK_DEREF`, `PK_FIELD`, `PK_INDEX`). The same code handles every kind:

| Place kind | Example | Notes |
|---|---|---|
| local | `x` | |
| parameter pointee | `*p`, `p->f` | its state comes from the contract (`entry_state`) |
| struct field | `s.f`, `s.a.b` | nesting up to `FIELD_DEPTH` (64) |
| array element | `a[i]`, `s.v[i]` | index-insensitive: every write is a weak update; stores through it are checked like stores into the field (b10) |
| global | `g`, `g.f` | owned globals take moves (f14); `ref(static)`/`ref(region)` globals check what they get |
| out-parameter | `*out` | `T *own *uninit out`, `T *ref(a) *out` |
| region-held | `x.name` with a `ref(region)` field | holds loans of the region it came from |

`lval_ann` gives a place's annotation when the place's shape matches the
node's. That makes body nodes that came from a plain definition read the
contract's annotations (h47).

### Memory states

Each owned place has a bit set: UNINIT, INIT, MOVED, FREED, NUL, UNKNOWN.
On top of the bits:

* `fresh`: new memory whose owned fields hold nothing yet (malloc,
  `alloc_like`).
* `zeroed`: new memory whose owned fields are NULL (calloc,
  `zalloc_like`, a memset to 0).

Both are cleared by `mem_forget` when the memory changes. A join keeps
`zeroed` only if both sides had it, and `c ? calloc(..) : malloc(..)` is
neither.

### Loans

Loans sit in per-variable sets (outer / inner), as in Polonius. There are
four kinds:

* place loans (`&x`);
* parameter placeholders (the caller's lifetimes);
* region loans (a region opened here);
* the base region loan (the caller's current region).

A callee's implicit `'region` is the caller's current region. It counts
for results, out-parameters, struct arguments it may fill (h42), and
globals it may store into (h56). A set holding more than a few loans of
one region holds that region's summary loan instead (`region_cap`, p05).

### Status

A call with `on_ok`/`on_err` effects gets a site tag. Places it changed
carry the tag together with their state on success (`okb`) and on failure
(`errb`). A test of the status picks one of them (`refine_status`,
`apply_site`). A variable holds either a status or a flag made from one
(`failed = f(..) != 0`, f12). A join merges each status variable's two
sides (f16). Constants and counts returned by the body are classified
(`ret_outcome`, f11).

## The matrix

`tools/matrix.py` generates small C files, called cells. Each cell is one
primitive or annotation in one context, written as a bad function and an
ok function. It runs lendle on them with `make matrix` or as part of
`tests/run_tests.py`. A bad function must report the expected error on
its marked line. An ok function must report nothing. Cells with a Rust
twin are compiled by `rustc` with `--rust`, to check that the verdict is
Rust's.

Groups: ownership (use after free/move, double free, overwrite, free
while borrowed, leak, across local/field/nested/heap/param/own
param/out/global/element), init, escape, conflicts, lifetimes, contract
(definition vs prototype, allocator attributes), caller effects
(drop/clear/uninit/on_ok across contexts), regions, status (each way C
tests a status; temporaries taken on one outcome).

Cells known to be wrong carry a reason (`gap=` on the cell,
`KNOWN_GAPS`, `fp=`, `KNOWN_FPS`). They become `known-gap` / `known-fp`
markers, so one that starts working fails the run until its marker is
flipped. Of 147 cells, 9 are known gaps today, from two limits the README
already lists:

* **globals** (6 cells: use after free/move, double free, overwrite,
  free or write while borrowed): globals aren't flow-tracked. Rust
  needs `unsafe` for a `static mut` anyway.
* **array elements** (3 cells: use after free of an element of an array
  of owners, `uninit`/`on_ok` given an element of a local array of
  structs): elements aren't tracked one by one (k05, k07).

A new feature should come with cells for every context it applies to. A
hole then shows up as a failing cell, not as a report from a user.
