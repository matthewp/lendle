# Lendle: a borrow checker for C (prototype)

*Lendle* (say "LEN-dul") is the project; `lendle` is the binary.

`lendle` checks C code annotated with Rust-style ownership and borrowing
rules: owned pointers that move, shared (`ref`) and exclusive (`mut`)
borrows with non-lexical lifetimes, lifetime parameters on functions and
structs, and arena *regions*. The annotations are macros from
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
demos/wc/wc.c:121:10: error: cannot borrow '*buf' as mutable because it is also borrowed as shared
  121 |   upcase(buf);
      |          ^
demos/wc/wc.c:114:39: note: borrow of '*buf' created here
  114 |   const char *ref(_) w = longest_word(buf, &wlen);
      |                                       ^
demos/wc/wc.c:123:59: note: borrow later used here
  123 |   printf("longest word: %.*s (%zu letters)\n", (int)wlen, w, wlen);
      |                                                           ^
```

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

Each file is parsed as C23 (`-std=c23 -D__LENDLE__`). Only files that
say `#pragma lendle checked` are checked; for any other file the tool warns and
does nothing. Errors use the normal clang format, with notes pointing at the
borrow or move involved. A file that doesn't compile gets only its compile
errors; the borrow checker skips it. The exit status is non-zero if there were errors.
`--debug` dumps the dataflow state per CFG block, `--profile` prints where
the time went, and `--dump-ir` prints the IR the front end hands to the
checker core (see "How it works") instead of checking.

## The annotations

| Write | Means |
|---|---|
| `char *own p` | `p` owns what it points to. Assigning or passing it **moves** it. It must be freed or moved before its scope ends. |
| `const char *ref(a) s` | shared borrow with lifetime `a` (any number at once, read-only) |
| `char *mut(a) s` | exclusive borrow with lifetime `a` (no other access while it's alive) |
| `ref(_)` / `mut(_)` | anonymous lifetime (elided) |
| `ref(static)` | lives forever (string literals, globals) |
| `ref(region)` / `mut(region)` | belongs to the innermost open region (see below) |
| `lifetimes(a, b) T f(...)` | declares the lifetime names a function uses |
| `struct lifetimes(a) iter { const int *ref(a) cur; };` | a struct with a lifetime parameter |
| `struct LT(iter, a) it` | a struct type with its lifetime argument(s) |
| `region_mark size_t arena_mark(...)` | calling it opens a region; the result names it |
| `region_release void arena_release(..., size_t m)` | closes region `m` and all regions opened after it |
| `#pragma lendle checked` | check this file |
| `unchecked { ... }` | escape hatch: no diagnostics inside (effects still tracked) |

Type annotations go **right after the `*` they qualify**: `char *own p`,
`void *mut(r) f(...)`. Clang rejects `own char *p`. A lifetime list goes
before a function declaration or between `struct` and the tag.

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
  stored, freeing the struct leaks it. After a local struct is passed by
  `mut`, its owned fields are still owned and must be freed.
* **Null.** `if (!p)`, `if (p == NULL)`, `while (p)` and so on are understood:
  on the null branch `p` holds nothing, so returning without freeing it is
  fine.
* **Borrows.** Passing or assigning a pointer to a `ref`/`mut` destination
  borrows what it points to (`*buf`). `&x` borrows `x`. A borrow stays alive
  as long as some variable that may hold it is still going to be used: that's
  non-lexical lifetimes. While a shared borrow is alive the place can't be
  written, mutably borrowed, moved or freed. While a mutable borrow is alive
  the place can't be used at all, except through that borrow. Writing through
  a `ref` is an error. A `mut` can't be made from a `ref`. Two arguments of
  one call can't conflict (`sb_append(sb, sb_view(sb))`). Borrows of a local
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
  none may be open at return.
* **Unannotated pointers** in checked code (parameters, returns, locals,
  fields, globals) are errors. Exceptions: `main`'s parameters, function
  pointers, and `unchecked` blocks.
* **libc** needs no annotated headers. `malloc`, `calloc`, `aligned_alloc`,
  `strdup`, `strndup`, `fopen`, `fdopen`, `tmpfile` and `open_memstream`
  return owned pointers. `free` and `fclose` consume their argument.
  `realloc` consumes its argument and returns a new owner. Any other
  unannotated function borrows its pointer arguments for the call (`mut` if
  the parameter points to non-const), and the pointer it returns is assumed
  to borrow from all of them (so `strchr(line, ',')` borrows `line`). A
  redeclaration with annotations overrides all of this.

## The demos

Each lives in `demos/<name>/<name>.c`. Bug variants are `#ifdef BUG_...`
blocks, so each is a small, realistic edit of the working program, with the
expected diagnostic in a comment. `input.txt`, `args.txt` and `expected.txt`
drive the run test.

| Demo | What it does | What it shows | Bug variants |
|---|---|---|---|
| `rpn` | RPN calculator on a linked-list stack | owned `next` fields, moving nodes in and out of a borrowed struct, freeing a list | push forgets to link, pop loses the rest of the list, pop reads a freed node, free loop UAF, leak on the error path, use after `stack_free` |
| `wc` | line/word/byte count + longest word | realloc'd owned buffer, a function returning a borrow into it (NLL: mutate again once the borrow is dead) | stale pointer after realloc, return a local array, mutate/free while the word is borrowed, leak on empty input, double free |
| `strbuild` | string builder joining argv into a sentence | iterator invalidation: views vs append (which may realloc) | view kept across append, `sb_append(sb, sb_view(sb))`, reserve loses the buffer, `sb_free` leaks the data, use after `sb_finish`, leak |
| `revlines` | prints lines in reverse (tac) | an owned, realloc'd array of `struct LT(line, _)` whose fields borrow the input buffer | mutate the buffer while the table is used, free it while the table is used, leak |
| `fields` | `cut -d, -fN \| uniq` | struct lifetime iterator; `split_next` with lifetimes `a` (the line) and `b` (the iterator) | keep a borrowed field across `fgets` (must copy), clobber the line, return the iterator instead of the field, leak |
| `tokenize` | tokenizer with a per-line arena | regions: `arena_mark`/`arena_release`, allocations in the innermost region, `unchecked` arena internals | keep a token after release, `continue` between mark and release, `break` with the region open, return inside a region, free the arena while tokens are alive |

### Sample diagnostics (one or two per demo)

```
$ lendle demos/rpn/rpn.c -- -Iinclude -DBUG_POP_LOSE_REST
demos/rpn/rpn.c:59:3: error: freeing 'n' leaks 'n->next', which it owns
   59 |   free(n);
      |   ^
demos/rpn/rpn.c:61:3: error: 's->head' is moved out of a borrowed struct and not replaced before returning
   61 |   return true;
      |   ^
demos/rpn/rpn.c:56:3: note: moved here
   56 |   struct node *own n = s->head;
      |   ^

$ lendle demos/rpn/rpn.c -- -Iinclude -DBUG_PUSH_OVERWRITE
demos/rpn/rpn.c:49:3: error: assigning to 's->head' leaks the owned pointer it held
demos/rpn/rpn.c:49:3: error: cannot move 'n' while 'n->next' is moved out or uninitialized

$ lendle demos/wc/wc.c -- -Iinclude -DBUG_STALE_AFTER_REALLOC
demos/wc/wc.c:30:7: error: use of moved value 'buf'
   30 |       buf[len] = '\0';
      |       ^
demos/wc/wc.c:24:34: note: moved here
   24 |       char *own bigger = realloc(buf, cap);
      |                                  ^

$ lendle demos/strbuild/strbuild.c -- -Iinclude -DBUG_VIEW_ACROSS_APPEND
demos/strbuild/strbuild.c:91:15: error: cannot borrow '*sb' as mutable because it is also borrowed as shared
   91 |     sb_append(sb, argv[i]);
      |               ^
demos/strbuild/strbuild.c:88:41: note: borrow of '*sb' created here
   88 |     const char *ref(_) before = sb_view(sb);
      |                                         ^
demos/strbuild/strbuild.c:92:31: note: borrow later used here
   92 |     printf("%2d: %s|%s\n", i, before, sb_view(sb) + had);
      |                               ^

$ lendle demos/strbuild/strbuild.c -- -Iinclude -DBUG_APPEND_SELF
demos/strbuild/strbuild.c:100:17: error: cannot borrow '*sb' as mutable because another argument of the same call borrows it
  100 |   sb_append(sb, sb_view(sb));
      |                 ^
demos/strbuild/strbuild.c:100:13: note: borrow of '*sb' created here

$ lendle demos/revlines/revlines.c -- -Iinclude -DBUG_TABLE_OUTLIVES_TEXT
demos/revlines/revlines.c:88:3: error: cannot free 'text' because it is borrowed
   88 |   free(text);
      |   ^
demos/revlines/revlines.c:62:3: note: borrow of '*text' created here
   62 |   const char *ref(_) p = text;
      |   ^
demos/revlines/revlines.c:89:32: note: borrow later used here
   89 |   printf("first: %.*s\n", (int)lines[0].len, lines[0].start);
      |                                ^

$ lendle demos/fields/fields.c -- -Iinclude -DBUG_KEEP_BORROW
demos/fields/fields.c:60:16: error: cannot borrow 'line' as mutable because it is also borrowed as shared
   60 |   while (fgets(line, sizeof line, stdin)) {
      |                ^
demos/fields/fields.c:62:44: note: borrow of 'line' created here
   62 |     struct LT(splitter, _) it = split_init(line, ',');
      |                                            ^
demos/fields/fields.c:76:9: note: borrow later used here
   76 |     if (prev && prev_len == len && memcmp(prev, field, len) == 0)
      |         ^
demos/fields/fields.c:61:5: error: cannot assign to 'line[]' because it is borrowed

$ lendle demos/tokenize/tokenize.c -- -Iinclude -DBUG_KEEP_TOKEN
demos/tokenize/tokenize.c:167:5: error: region released while 'first' still points into it
  167 |     arena_release(a, m);
      |     ^
demos/tokenize/tokenize.c:138:31: note: allocated from the region here
  138 |     struct LT(tokens, _) ts = tokenize(a, line);
      |                               ^
demos/tokenize/tokenize.c:170:7: note: borrow later used here
  170 |   if (first)
      |       ^

$ lendle demos/tokenize/tokenize.c -- -Iinclude -DBUG_SKIP_COMMENT
demos/tokenize/tokenize.c:136:7: error: open regions differ between the paths that meet here
  136 |       continue;
      |       ^
demos/tokenize/tokenize.c:133:16: note: this region is open on one path but not the other
  133 |     size_t m = arena_mark(a);
      |                ^
```

## Tests

`make test` runs `tests/run_tests.py`:

* **Unit tests** (`tests/unit/*.c`): small functions, each either clean or
  carrying `// expect-error: <text>` on the line where the error must appear,
  like `clang -verify`. Every expected error must be reported and nothing
  else may be.
* **Demos**: (a) build with gcc and clang at `-O2 -Wall -Wextra -Werror`, run
  them, and compare the output with `expected.txt`; (b) run the checker on
  the correct version, which must give zero diagnostics; (c) run it once per
  bug variant (`-DBUG_X`; expectations are written `expect-error(BUG_X):`).
* **Same machine code**: for every demo, strip the annotations out of the
  source textually, compile both versions with gcc and with clang at `-O2`,
  and diff `objdump -d`. They are identical.

* **Self-check**: every file of the C checker core (`core/`) must say
  `#pragma lendle checked` and pass `lendle` with no diagnostics at all, and
  the number of `unchecked { }` blocks in it may not exceed 2 (see
  "Self-check" below).

Current result: **78 passed, 0 failed** (6 demos with 30 bug variants, 10
unit-test files, 7 self-check files plus the unchecked-block budget).

## How it works

Lendle has two halves joined by a small IR in plain C structs:

```
 C source ──► front end (C++, clang) ──► IR (include/lendle_ir.h) ──► checker core (C) ──► diagnostics
              parse, pragmas,             types, signatures,      places, loans,          back through
              annotations, CFG            vars, blocks, nodes     liveness, dataflow      clang's engine
```

* **Front end** (`tool/`, C++). `tool/main.cpp` runs a `ClangTool` over the
  files with a fixed compilation database. The `FrontendAction` registers a
  `PragmaHandler` for `#pragma lendle checked` / `lendle unchecked` (the `unchecked`
  macro is `_Pragma("lendle unchecked")`; the block it precedes is found by
  source position). `tool/Annotations.cpp` reads the annotations:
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
  `check.c` builds signatures (libc builtins, elision) and checks
  declarations; `analyze.c` analyses function bodies:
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
`core/` (and the IR header `include/lendle_ir.h`) is annotated with `lendle.h`
and says `#pragma lendle checked`, and `make test` runs lendle over each
`core/*.c` and requires zero diagnostics:

```sh
for f in core/*.c; do build/lendle $f -- -Iinclude; done   # silent
```

It's an honest check, not a formality. Deleting a `free(D->seen)` from
`check.c`, using a buffer after freeing it, or leaving a pointer local or
field unannotated all make it fail. The core is about 3,800 lines and is checked in about a
tenth of a second per file.

### `unchecked` blocks: 2

Both are in `core/arena.c`, and they are the same pattern:

1. `arena_release(const struct arena *ref(_) a, size_t mark)`
2. `arena_alloc(const struct arena *ref(region) a, size_t n)`

The region annotations require the arena to be passed as a shared `ref`.
Allocations borrow the arena under the `region` lifetime, and many of them
are alive at once. Yet both functions have to change the chunk list
behind that shared reference. This is interior mutability (Rust's `Cell`
or `UnsafeCell` inside a bump allocator such as `bumpalo`), and lendle.h
has no way to say it. Each block casts the `const` away and touches only
the chunk list. Nothing else in the core needs `unchecked`. The test runner
counts the blocks (comments stripped), so a third one fails `make test`
until this section is updated.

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

9. **Interior mutability** (the arena). See the two `unchecked` blocks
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
    equivalent.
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

## What is not checked (honest limitations)

* **Intraprocedural only.** Callees are trusted to honour their signatures,
  and the body of an unannotated function isn't checked at all. An
  unannotated callee is assumed not to keep the pointers it is given.
* **One pointer level.** Ownership is tracked for the outermost pointer of
  each place. `char *own *own` (an array of owned strings) isn't tracked
  per element.
* **Index-insensitive.** `a[i]` and `a[j]` are the same place, so borrowing
  one element borrows the whole array.
* **One loan set per variable for struct contents.** Fields are merged;
  only parameter loans are filtered by the field's lifetime. That can give
  false positives with several lifetimes on one struct inside one function.
* **No outlives relations between named lifetimes** (Rust's `'a: 'b`).
  Different names are unrelated.
* **Writes into caller-visible memory are only partly checked.**
  `param->field = borrow` (through a borrowed struct parameter) is checked
  against the field's lifetime, but deeper paths (`param->a->b`) and
  pointer-to-pointer out-parameters (`*out = borrow`) aren't.
* **realloc** is modelled as consume-and-return. The real "on failure the
  old block is still yours" can't be expressed, so the demos exit on
  allocation failure.
* **Local struct values with owned fields** are leak-checked, including
  after the struct is passed by `mut` (its direct owned fields are then
  assumed to be set). Owned fields of structs *nested* inside a local struct
  are trusted once it's passed by `mut` (there's no `Drop`).
  Heap-allocated `struct T *own` objects are fully checked, which is why the
  demos use them.
* **Interior mutability** (`Cell`) can't be expressed; the arena in
  `core/arena.c` needs `unchecked` for it.
* **Globals are not tracked.**
* **Null tracking** only understands direct tests of a place (`p`, `!p`,
  `p == NULL`, through `&&`/`||`), not facts derived by other means.
* A **"may leak"** at a join is reported at the scope end, not on the
  offending path (e.g. at `out:` after a `goto`).
* After an error, the analysis continues as if the operation happened, so
  one bug can occasionally produce a second, related error.
* No unions, `setjmp`/`longjmp`, threads, or C++.
* Lifetime names on *local* variable annotations are ignored. Locals are
  inferred; only their kind (`own`/`ref`/`mut`) matters.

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
core/arena.{h,c}        the arena (the only unchecked code)
tests/run_tests.py      the test runner (make test)
bench/                  generators, timing table (make bench), snapshot.sh
tests/unit/*.c          unit tests with expect-error comments
demos/<name>/           the demo programs and their run fixtures
```
