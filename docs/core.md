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
| ties (`tie`, `itie`, `atie`, `retout`, `inout`) | `minus_tied`, `shared_tie`, the result loan | `entry_state` (`tie_loan`), `check_retout` |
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
| element through a pointer | `p[i]`, `v->items[i].s`, `*(p + i)` | a pointer the function uses as an array points to many elements: one summary place, see "Elements of many" |
| global | `g`, `g.f` | owned globals take moves (f14); `ref(static)`/`ref(region)` globals check what they get |
| out-parameter | `*out` | `T *own *uninit out`, `T *ref(a) *out` |
| region-held | `x.name` with a `ref(region)` field | holds loans of the region it came from |

### Elements of many

A pointer the function uses as an array (indexed with anything but the
constant 0, stepped, offset, or copied to or from such a pointer; the
prepass `find_array_ptrs`, closed over copies) points to many elements,
as an array of more than one does. Its pointee is one summary place
(`many`) for every element, printed `p[]` (`v->items[].name`). A
trailing one-element array field reached through a pointer (the struct
hack) is the same. Owners in a summary (`loose`) have a weak,
index-insensitive state, as Rust treats a slice's elements:

* a release (move or free of some element) adds MOVED or FREED to what
  they may be, and marks the summary `RELEASED` for good;
* a store refills the element released last, whichever index it was:
  push, swap-remove (`a[i] = a[--n]`) and the destructor loop are clean;
* no use-after-free, double free or overwrite check on a summary (it
  can't tell indexes apart: h73 (a) and (d) are known gaps by design);
* still checked: a field taken through a borrowed base and never refilled
  (the put-back duty), moving out from behind a shared pointer, and
  freeing (or leaving) a block whose owners were never released on any
  path (a leak);
* an `uninit` / `drop` / `clear` parameter that is indexed or offset is
  `[repointed-param]`: the contract is about the element it points to.

### The put-back duty

A take (move or free) of an owned place reached through a pointer that
doesn't own what it points to (anywhere on the path, even behind an
owner: `o->h->s` with `o` owned and `h` a borrow) must be put back before
whatever holds that pointer changes or ends: the borrow variable is
re-pointed or goes out of scope, the owned holder is freed or returned,
a by-value holder parameter leaves (h72). An owned local remembers the
place it was taken from (`n = l->head`), and a NULL test of it discharges
the duty on the null branch: nothing was taken (f23, a pop or drain).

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
| a call (not to libc) | every entry it could reach and write is forgotten (`call_forget_reached`): entries behind a pointer, or in a variable whose address is taken anywhere in the function, whose holder struct (or a pointer slot to their target type) the arguments' types reach; a `void *` argument reaches everything (h74) |
| a join where one side has no entry for a field | it may point anywhere (`ALIAS_UNKNOWN`) |

An entry is exact (one known place) or not. Through an exact one, a
move or free is carried to the original, whose own rules then apply.
An exact step composes with what it leads to (`pw = &w`, `w.h` ->
`{&u, &v}`: `pw->h->s` is `u.s` or `v.s`, k11). Through an inexact one
(`{&a, &b}`, `c ? &a : &b`), the move stays on
the path as written, which must be put back before the pointer changes
(`moved_through`), as for a local borrow; a `drop` effect moves each
possible original. A field with no entry may point anywhere. Union
members aren't followed. `ALIAS_NULL` marks a field or element known
to point nowhere (NULL, or an initializer that leaves it out).

`lval_ann` gives a place's annotation when the place's shape matches the
node's. That makes body nodes that came from a plain definition read the
contract's annotations (h47).

### Memory states

Each owned place has a bit set: UNINIT, INIT, MOVED, FREED, NUL, UNKNOWN
(and RELEASED on a summary, see "Elements of many"). A struct copied
out of a shared borrow (`*dst = *src`, `memcpy` from one) is a bitwise
copy: nothing moves out of the source, and the destination's owned
fields are UNINIT (marked COPIED, for the message) until stores give
them values of their own (f25, "copy, then replace the owners").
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
these kinds:

* place loans (`&x`);
* parameter placeholders (the caller's lifetimes);
* region loans (a region opened here);
* the base region loan (the caller's current region);
* the `va_arg` loan: a pointer read from `...` is borrowed for the call
  only, under a lifetime that matches nothing, so it can't be kept in a
  `'static` place, returned or stored where the caller can see it (h75).
* the result loan (`RES_LOAN`): a call's result that an out-parameter
  borrows from (`ref(return)`), until the result is assigned and the loan
  becomes a loan of what the variable points to.

A field's lifetime is read through the types of the structs that contain
it (`struct LT(hold, static) *x`: `x->h` needs `'static`). A borrow stored
through a pointer whose target isn't known exactly (a list cursor, a
call's result, `c ? x : &tmp`, a holder in a table, a `void *` parameter
cast to a struct) but which holds a parameter's loan may land in the
caller's memory: a local's address or region memory opened here is
refused there (`check_store_inexact`, k10; fail closed, though the field
lifetime is lost on such a path).

A callee's implicit `'region` is the caller's current region. It counts
for results, out-parameters, struct arguments it may fill (h42), and
globals it may store into (h56). A set holding more than a few loans of
one region holds that region's summary loan instead (`region_cap`, p05).

### Borrows tied to a parameter or the result

A lifetime can be named after a parameter of the same declaration, or
after the result. This is sugar over the lifetimes above: `build_sig`
(`param_lt`, `sub_lt`) resolves each name to a lifetime or a loan before
anything else reads the contract, so calls and the body see one contract
as usual.

* **`T *ref(p) x` / `T *mut(p) x`**: `x` borrows from what parameter `p`
  points to. If `p` is a borrow, that is `p`'s own lifetime (written or
  elided: an elided one gets a name of its own). If `p` is `own`, it is a
  loan of the caller's argument: the cursor lives as long as the buffer
  stays where it is, and dies when the buffer is moved, freed or
  reallocated (`LT_OWNP`, no placeholder of the caller's).
* **`T *ref(return) *uninit out`**, **`struct LT(s, return) *uninit
  out`**: what the out-parameter points to borrows from the result. With
  an `own` result, that is the result's memory (`retout`); with a borrowed
  result, it is the result's lifetime.
* **`T *ref(p, return) *io`**: an in/out cursor (`p` own, the result own).
  In, it borrows from what `p` points to; out, from the result.
* **`lifetimes(...)` wins**: a name declared there is that lifetime even
  if a parameter has the same name.

At a **call**, arguments tied to an `own` parameter are taken in with
it: the owner's move skips the shared loans of those arguments
(`minus_tied`), since the callee knows they point into it. Any other
borrow of the owner still makes the move an error, and so does a tied
argument used after the call (unless the call gave it a new value): the
move ended it. A `ref(return)` result gets a result loan (`RES_LOAN`) that
the out-parameter takes. The result must be assigned to a variable or a
field, or returned (`res_dest`); then `res_bind` turns that loan into a
loan of what the variable points to. Anything else is `[untracked-place]`.

The **body** starts with a loan on `*p` in each parameter tied to `p`
(`tie_loan`), so moving, freeing or reallocating `p` while the cursor is
live, or writing `*p` while a shared one is, is an error. Each return
checks every `ref(return)` out-parameter (`check_retout`): what it points
to must be the result loan of this return's value or inside the buffer
returned; a loan of another owner is `OutNotResult`. A strong store
`*out = x` replaces what `*out` held (`out_store`, `store`), so an in/out
cursor is moved to the new buffer by `*p = NULL; ...; *p = n + off;`.
Without the reset, the old cursor is still in `*p` when the old buffer
is reallocated, and that is an error, as it is in Rust.

**The context object** (`f(d, d->x)`) stays an error when either side
may write, with or without a tie: `mut(d)` gets no exemption. Only a
shared tie, `const T *ref(d) x`, lets the field go along with its struct
(`shared_tie`), since the callee then can't write `*d` while it uses `x`.

What can't be said is an error in the declaration (`TieBad`,
`[annotation-arg]`): a name that isn't a pointer parameter or a declared
lifetime; a result or out-parameter tied to an `own` parameter (it is
gone after the call: use `ref(return)`); a cycle; `ref(return)` on an
input, on a function whose result isn't a pointer, or as a
`lifetimes(...)` name; `ref(x, return)` anywhere but an in/out cursor of
an own `x`; two names on a struct field. Function pointer types don't
carry parameter names, so a function with ties can't be converted to one
(`FnPtrMismatch`), and `ref(return)` in a function pointer type is an
error at its calls (`ref(x)` there is a lifetime named `x`, which must be
declared).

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
| `[untracked-place]` | an owner is freed, moved or overwritten through storage a call returned, one of two places (`c ? &a : &b`), `va_arg` or another expression lendle doesn't follow; the result of a call that an out-parameter borrows from (`ref(return)`) is used other than by assigning or returning it | name the owner as a plain place; assign the result first |
| `[untracked-effect]` | an `uninit` / `drop` / `clear` effect on what such an argument points to; an owner, or a struct with owners by value, passed in the `...` of a function not known to only lend it (libc and printf- or scanf-style `format` functions lend; a pointer to non-const data there is lent mutably, h75); an `__atomic_*` builtin on a pointer or struct object (no signature to check, h76) | pass a plain place, or the owner as a named parameter; a plain load or store |
| `[untracked-type]` | a pointer type spelled in a way the front end doesn't read | write the type out |
| `[annotation-arg]` | an `ok_if` / `ok_unless` argument that isn't an integer constant or NULL; a `ref(p)` / `ref(return)` that can't be modelled ("Borrows tied to a parameter or the result"), including a `ref(return)` in a function pointer type | write a constant; tie it another way, or call the function by name |
| `[untracked-fnptr]` | a function pointer value whose function can't be told (a call's result whose type can't be read, a `void *` made into an annotated function pointer type, a function pointer type converted to one of another shape: `void (*)(void)` as a carrier, b15) | convert the function by name |
| `[repointed-param]` | a parameter with an exit obligation (`uninit`, `drop`, `clear`, an out-parameter) that the body assigns, steps, adds to or indexes | use another variable |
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
and arrays of owners. Round 5 added **elements through a pointer**
(`heap_element_*`: a heap block of owners or of structs with owners, a
borrowed pointer used as an array), **holder location** for the put-back
duty (`duty_holder`: freed, returned, by value, nested by value, and a
pop whose take is tested NULL) and **callee route** to a holder
(`callee_route`: a context struct, `**`, a table, a `void *` context, a
slot's address). **Ties** (`tie_*`) put a cursor's buffer in each place
kind (local, field, heap, parameter) under each way a cursor goes wrong
(a second cursor across the call that takes the buffer, plain and in/out;
the new cursor after a free; a write while a shared cursor is live; an
untied cursor; a result with nowhere to go), put the tie in each position
in the callee (parameter, out, in/out, struct out, result, a write, a
forwarding call), and cross the context object with the place of the
struct (plain and `mut(d)` stay errors, a shared tie passes).

Cells known to be wrong carry a reason (`gap=` on the cell,
`KNOWN_GAPS`, `fp=`, `KNOWN_FPS`). They become `known-gap` / `known-fp`
markers, so one that starts working fails the run until its marker is
flipped. Of 424 cells (55 with a Rust twin), 14 are known gaps today,
from two limits the README already lists:

* **globals** (6 cells: use after free/move, double free, overwrite,
  free or write while borrowed): globals aren't flow-tracked. Rust
  needs `unsafe` for a `static mut` anyway.
* **array elements** (8 cells: mistakes with an element of an array of
  more than one owner, or given to a call): elements aren't tracked one
  by one (k05, k07).

No cell carries a known false positive. (The 8 that did, a pointer
kept in a table or a struct field, are fixed by following such pointers
as aliases: "Pointers kept in fields and elements" above.)

A new feature should come with cells for every context it applies to. A
hole then shows up as a failing cell, not as a report from a user.

## Proposal: raw pointers (not implemented)

Doubly linked and intrusive structures (curl's `Curl_llist`,
for one) are trusted whole today: a node is pointed to by its
owner and by its neighbour's back pointer, and no annotation says what
the back pointer is. Rust's answer is a raw pointer (`*const T`,
`*mut T`): a pointer the borrow checker doesn't follow, which only
`unsafe` code may dereference. The proposal is the same for C, as one
more pointer kind next to `own`, `ref` and `mut`:

* **`T *raw p`**: a pointer with no loan and no ownership. It may sit in
  a parameter, a local, a field or a result. A struct whose only
  non-owning pointers are `raw` needs no lifetimes.
* **Making one is checked code.** Any pointer converts to `raw`: `n->prev
  = p` stores no loan (so `p`'s memory may be freed later) and moves
  nothing (an owner stays owned). Copying, comparing, NULL tests and
  pointer arithmetic on raw pointers are checked code too.
* **Using one is `unsafe`.** Reading or writing through a raw pointer,
  or converting it back to a borrow or an owner, is an error outside an
  `unsafe` block (`[raw-deref]`, fail closed). Inside, the result is what
  the code says it is, like the result of an `unsafe` function: `unsafe {
  struct node *ref(_) prev = n->prev; }`.
* **The contract.** A `raw` parameter is a promise not to keep a loan:
  callers lend nothing and move nothing by passing one. A `raw` result
  carries no lifetime. Redeclarations and function pointer types compare
  the kind like the others.
* **No duties.** A `raw` field is not freed, put back or initialised by
  the ownership rules; `drop` / `clear` / `uninit` ignore it.

For a doubly linked list this would read `struct list_node { struct list_node *raw prev;
struct list_node *own next; void *value; }` and `list->tail` raw: the
file is checked, and each back-pointer dereference (`node->prev->next =
node->next`) is a one-line `unsafe` block, instead of a trusted file.
The matrix would get a `raw_*`
group: converting from each place kind (no loan, no move), each use
outside `unsafe` (refused), and the duties (none), with Rust twins
using `*mut T`.

Open questions: whether `raw` should also exist on the pointee of an
out-parameter (`T *raw *out`, for a list's tail cursor), and whether
`unsafe` blocks that convert raw back to a borrow should be allowed to
name its lifetime (`ref(a)`), as Rust allows `&*p` to take any lifetime.
