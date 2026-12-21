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
The merge is done once per function (cached by canonical declaration), so
a function declared n times costs O(n) (p06).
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
| array element | `a[i]`, `s.v[i]` | one place for every element. Of a one-element array (`typedef struct sb sb_t[1]`), it is tracked like a field, and an argument by decay is that element (h65). Of an array of more than one owner (or of structs holding owners), it has no state (`loose`: it may hold an owner or not), so correct code is accepted (f19) and mistakes go unseen (k05). Stores through it are checked like stores into the field (b10). A pointer element of a larger array has one alias entry for all elements, which a store only adds to (see "Pointers kept in fields and elements") |
| global | `g`, `g.f` | owned globals take moves (f14); `ref(static)`/`ref(region)` globals check what they get |
| out-parameter | `*out` | `T *own *uninit out`, `T *ref(a) *out` |
| region-held | `x.name` with a `ref(region)` field | holds loans of the region it came from |

### Pointers kept in fields and elements

A pointer held in a place is an alias of what it points to, whatever
the place: a local borrow `p = &v`, a field `w.h = &v`, an element
`t[0] = &v`. The state's alias map (`S->alias`) is keyed by place (a
variable's place id is the variable's), and `aliases()` resolves a path
through the first pointer on it that has an entry: `w.h->s` is `v.s`.
`canon` follows the chain, so ownership state lives on one place
however it is reached, and every primitive (moves, frees, effects,
stores into caller-visible memory, region checks) works through it
without knowing:

| Event | What happens to the entries |
|---|---|
| a pointer stored into a field or element (`store`, `init_list`) | `alias_store`: the entry of the place it names after `canon`, if that place is one storage location (`precise_key`: each pointer on its path owned, or a parameter the body hasn't re-pointed); else every entry of that shape is forgotten (`alias_forget_like`) |
| an element of an array of more than one (`summary_place`) | the entry only grows (a weak update) |
| a struct copied (`w2 = w`) | its entries are copied (`alias_copy`) |
| contents changed: overwritten, moved, freed, lent mutably, `memset`, an out-parameter (`erase_sub`, `lend_mut`, `out_store`) | the entries at and below are forgotten (`alias_forget_below`, `alias_forget_at`) |
| a store through a global or storage with no place | every entry of that shape is forgotten |
| a join where one side has no entry for a field | it may point anywhere (`ALIAS_UNKNOWN`) |

An entry is exact (one known place) or not. Through an exact one, a
move or free is carried to the original, whose own rules then apply.
Through an inexact one (`{&a, &b}`, `c ? &a : &b`), the move stays on
the path as written, which must be put back before the pointer changes
(`moved_through`), as for a local borrow; a `drop` effect moves each
possible original. A field with no entry may point anywhere. Union
members aren't followed. `ALIAS_NULL` marks a field or element known
to point nowhere (NULL, or an initializer that leaves it out).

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
(`ret_outcome`, f11). A status local holding different constants on the
two sides of a join (`rc = -1; ... rc = 0; out: return rc;`) is pending on
a pseudo site for the function's own test (`self_site`), so `return rc`
is checked per outcome (f18).

## Fail closed

Every rule above needs a place, a value or an effect lendle can name.
When it can't, that is an error with a stable tag, never a skipped check
(round 4: each silent fallback was a hole). What it can name, it names
the same way however it is spelled: `place_of` / `pointee_of` give
`x`, `(x)`, `*&x`, `(&x)->f`, `(&x)[0]` and `&*p` one place, and
ownership state is kept on the place an exact alias chain names
(`canon`: `p = &v; q = p; q->s` is `v.s`).

| Tag | When | Instead |
|---|---|---|
| `[untracked-place]` | an owner is freed, moved or overwritten through storage a call returned, one of two places (`c ? &a : &b`), `va_arg` or another expression lendle doesn't follow | name the owner as a plain place |
| `[untracked-effect]` | an `uninit` / `drop` / `clear` effect on what such an argument points to; an owner passed in the `...` of a function not known to only lend it (libc and printf- or scanf-style `format` functions lend) | pass a plain place, or the owner as a named parameter |
| `[untracked-type]` | a pointer type spelled in a way the front end doesn't read | write the type out |
| `[annotation-arg]` | an `ok_if` / `ok_unless` argument that isn't an integer constant or NULL | write a constant |
| `[untracked-fnptr]` | a function pointer value whose function can't be told (a call's result whose type can't be read, a `void *` made into an annotated function pointer type) | convert the function by name |
| `[repointed-param]` | a parameter with an exit obligation (`uninit`, `drop`, `clear`, an out-parameter) that the body assigns, steps or adds to | use another variable |
| `[nesting-depth]` | owned fields nested more than 64 structs deep by value | hold the inner struct by pointer |

Two things stay untracked by design and are listed as limitations, not
silences: globals (except stores into annotated ones) and the elements of
arrays of more than one owner. Value sources are followed too: an
assignment's value is the place assigned (`a = b = x`, `if (!(p =
malloc(n)))`), a statement expression's is its last expression, `alloca`
memory is a borrow of the frame, and a `cleanup` attribute's function is
called on the variable at its scope end.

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

Generic dimensions cross the ownership primitives with the other ways C
writes the same thing: **place spelling** (`(x)`, `*&x`, `(&x)[0]`,
`(&v)->s`, `(*q).s`), **how a place is reached** (an alias, an alias of
an alias, `**`, `&v.s`, a table of pointers, a struct holding a pointer,
storage a call returned), **type spelling** (typedef, an annotation on a
typedef, `__auto_type`, `typeof`, a const owner) and **value source**
(assignment as a test and as a value, statement expression, `?:`, comma,
cast, realloc). **Held pointers** (`held_*`) cross the ways a pointer
is kept in a field or element (field initializer or assignment, nested
member, one-element table, table in a field, struct copy, through an
alias of the holder, heap holder) with the ownership primitives used
through either name, a borrow, a status, an escape and a region. Rows cover function pointer contracts in every
conversion spelling, a body re-pointing its parameter, scope-exit
cleanup, status spelling (in the body and at the caller), the arena rule
and arrays of owners.

Cells known to be wrong carry a reason (`gap=` on the cell,
`KNOWN_GAPS`, `fp=`, `KNOWN_FPS`). They become `known-gap` / `known-fp`
markers, so one that starts working fails the run until its marker is
flipped. Of 372 cells (44 with a Rust twin), 15 are known gaps today,
from two limits the README already lists:

* **globals** (6 cells: use after free/move, double free, overwrite,
  free or write while borrowed): globals aren't flow-tracked. Rust
  needs `unsafe` for a `static mut` anyway.
* **array elements** (9 cells: mistakes with an element of an array of
  more than one owner, or given to a call): elements aren't tracked one
  by one (k05, k07).

No cell carries a known false positive. (The 8 that did, a pointer
kept in a table or a struct field, are fixed by following such pointers
as aliases: "Pointers kept in fields and elements" above.)

A new feature should come with cells for every context it applies to. A
hole then shows up as a failing cell, not as a report from a user.
