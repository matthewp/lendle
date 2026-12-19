# bc-check: a borrow checker for C (prototype)

`bc-check` checks C code annotated with Rust-style ownership and borrowing
rules: owned pointers that move, shared (`ref`) and exclusive (`mut`)
borrows with non-lexical lifetimes, lifetime parameters on functions and
structs, and arena *regions*. The annotations are macros from
[`include/borrow.h`](include/borrow.h). In a normal build they expand to
nothing, so annotated code compiles with any C compiler, to identical
machine code. Under the checker they turn into clang attributes that
`bc-check` reads.

It is a standalone Clang libTooling program (like clang-tidy), and it comes
with six small, real CLI programs that use it. Each has a correct version
that passes the checker, builds with gcc and clang, and runs, plus bug
variants that the checker must flag.

```
$ bc-check demos/wc/wc.c -- -Iinclude -DBUG_MUTATE_WHILE_BORROWED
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
make            # cmake configure + build -> build/bc-check
make test       # unit tests + all demos (about 4 s)

build/bc-check file.c [more.c ...] [-- -Iinclude -DFOO ...]
```

Each file is parsed as C23 (`-std=c23 -D__BORROWCK__`). Only files that
say `#pragma bc checked` are checked; for any other file the tool warns and
does nothing. Errors use the normal clang format, with notes pointing at the
borrow or move involved. A file that doesn't compile gets only its compile
errors; the borrow checker skips it. The exit status is non-zero if there were errors.
`--debug` dumps the dataflow state per CFG block.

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
| `#pragma bc checked` | check this file |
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
  overwriting.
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
  can't outlive it, either at scope end or by being returned.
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
$ bc-check demos/rpn/rpn.c -- -Iinclude -DBUG_POP_LOSE_REST
demos/rpn/rpn.c:59:3: error: freeing 'n' leaks 'n->next', which it owns
   59 |   free(n);
      |   ^
demos/rpn/rpn.c:61:3: error: 's->head' is moved out of a borrowed struct and not replaced before returning
   61 |   return true;
      |   ^
demos/rpn/rpn.c:56:3: note: moved here
   56 |   struct node *own n = s->head;
      |   ^

$ bc-check demos/rpn/rpn.c -- -Iinclude -DBUG_PUSH_OVERWRITE
demos/rpn/rpn.c:49:3: error: assigning to 's->head' leaks the owned pointer it held
demos/rpn/rpn.c:49:3: error: cannot move 'n' while 'n->next' is moved out or uninitialized

$ bc-check demos/wc/wc.c -- -Iinclude -DBUG_STALE_AFTER_REALLOC
demos/wc/wc.c:30:7: error: use of moved value 'buf'
   30 |       buf[len] = '\0';
      |       ^
demos/wc/wc.c:24:34: note: moved here
   24 |       char *own bigger = realloc(buf, cap);
      |                                  ^

$ bc-check demos/strbuild/strbuild.c -- -Iinclude -DBUG_VIEW_ACROSS_APPEND
demos/strbuild/strbuild.c:91:15: error: cannot borrow '*sb' as mutable because it is also borrowed as shared
   91 |     sb_append(sb, argv[i]);
      |               ^
demos/strbuild/strbuild.c:88:41: note: borrow of '*sb' created here
   88 |     const char *ref(_) before = sb_view(sb);
      |                                         ^
demos/strbuild/strbuild.c:92:31: note: borrow later used here
   92 |     printf("%2d: %s|%s\n", i, before, sb_view(sb) + had);
      |                               ^

$ bc-check demos/strbuild/strbuild.c -- -Iinclude -DBUG_APPEND_SELF
demos/strbuild/strbuild.c:100:17: error: cannot borrow '*sb' as mutable because another argument of the same call borrows it
  100 |   sb_append(sb, sb_view(sb));
      |                 ^
demos/strbuild/strbuild.c:100:13: note: borrow of '*sb' created here

$ bc-check demos/revlines/revlines.c -- -Iinclude -DBUG_TABLE_OUTLIVES_TEXT
demos/revlines/revlines.c:88:3: error: cannot free 'text' because it is borrowed
   88 |   free(text);
      |   ^
demos/revlines/revlines.c:62:3: note: borrow of '*text' created here
   62 |   const char *ref(_) p = text;
      |   ^
demos/revlines/revlines.c:89:32: note: borrow later used here
   89 |   printf("first: %.*s\n", (int)lines[0].len, lines[0].start);
      |                                ^

$ bc-check demos/fields/fields.c -- -Iinclude -DBUG_KEEP_BORROW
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

$ bc-check demos/tokenize/tokenize.c -- -Iinclude -DBUG_KEEP_TOKEN
demos/tokenize/tokenize.c:167:5: error: region released while 'first' still points into it
  167 |     arena_release(a, m);
      |     ^
demos/tokenize/tokenize.c:138:31: note: allocated from the region here
  138 |     struct LT(tokens, _) ts = tokenize(a, line);
      |                               ^
demos/tokenize/tokenize.c:170:7: note: borrow later used here
  170 |   if (first)
      |       ^

$ bc-check demos/tokenize/tokenize.c -- -Iinclude -DBUG_SKIP_COMMENT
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

Current result: **66 passed, 0 failed** (6 demos with 30 bug variants, 6
unit-test files).

## How it works

* **Front end.** `tool/main.cpp` runs a `ClangTool` over the files with a
  fixed compilation database. The `FrontendAction` registers a
  `PragmaHandler` for `#pragma bc checked` / `bc unchecked` (the `unchecked`
  macro is `_Pragma("bc unchecked")`; the block it precedes is found by source
  position). All the work happens in an `ASTConsumer` (`bc::makeConsumer`),
  so a `-fplugin` wrapper could reuse it unchanged.
* **Annotations** (`tool/Annotations.cpp`). `annotate_type` attributes
  survive as `AttributedType` sugar in the declared types. The reader peels
  sugar level by level (typedefs included) to find which pointer level an
  annotation belongs to. Lifetime lists and region markers are
  `AnnotateAttr`s on the declarations.
* **Per function** (`tool/Checker.cpp`). The tool builds `clang::CFG` with
  `AddLifetime` (scope-end markers on every exit path, including early
  returns, `break` and `goto`) and `setAllAlwaysAdd`, so every subexpression
  is its own element in evaluation order. Then:
  1. backward **liveness** of local variables (bit vectors over dense
     variable ids, solved with a worklist). The "borrow later used here"
     note points at the nearest later use, found by a breadth-first search
     forward from the conflict, the way rustc's `find_use` does;
  2. forward **dataflow** to a fixpoint. The state holds:
     * the ownership state of each owned place (a may-set of uninit, init,
       moved, freed, null and unknown);
     * per variable, the set of **loans** its value may carry: "outer" for
       the pointer itself, "inner" for borrows stored inside what it points
       to or inside a struct value;
     * the integer tags from `region_mark` calls;
     * the stack of open regions.

     Branch conditions refine null-ness on each edge.
  3. a **reporting pass** over the fixed point. A loan is *in scope* at a
     point if some variable that is live after that point may hold it. Every
     access is checked against the loans in scope: read, write, move, free,
     borrow, storage end, and region release. Moves, leaks, region balance
     and return rules are checked along the way.
* **Places** are a local variable plus a path of field, deref and index
  steps (`s->head` is `s, *, .head`). Two places conflict when one is a
  prefix of the other.

### Where it differs from the plan

* **No separate IR.** Each CFG element is classified directly into the
  planned operations (use, move, borrow, assign, call, mark, release,
  storage-dead) by the transfer function. The abstract value of every
  subexpression is kept in a map, because the consumers (a move into an
  `own` destination, a borrow for a `ref` parameter, a deref) need the clang
  expression tree to decide what a read means. A materialized IR would
  mostly duplicate that tree; it would be the natural next step if the
  analysis were to be shared with a plugin or another front end.
* **Loan sets instead of region variables and outlives constraints.**
  Instead of inferring a region per reference and solving outlives
  constraints by graph reachability, loans are propagated along assignments
  as sets (Polonius-style subset propagation). A borrow made through another
  borrow inherits that borrow's loans, which is the reachability. For
  intraprocedural code this gives the same answers as NLL's location-based
  regions, with less machinery, and it makes the notes ("created here",
  "later used here") easy to produce.

## Performance

`make bench` generates large inputs (`bench/gen.py`) and times bc-check
against `clang -fsyntax-only` on the same file (`bench/run.py`; every run is
capped at 1500 MB of address space, `BENCH_MEM_MB` to change it, and at
`BENCH_TIMEOUT` seconds, default 60). The cases:

* `many:N`: N small functions (a string-buffer module, copied N times);
* `straight:N`: one function with N blocks of borrow/own code in a row;
* `loop:N`: the same N blocks inside a `while` loop;
* `switch:N`: N cases in one `switch`;
* `wide:N`: N owned pointers all live at once across N branches (the worst
  case: the state really is N places big at every one of the N points).

`bc-check --profile` prints where the time went (CFG, liveness, fixpoint,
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
* **Local struct values with owned fields** are only leak-checked while
  their fields are assigned in the function itself. Once the struct is
  passed by `mut` to a function, its fields are trusted (there's no `Drop`).
  Heap-allocated `struct T *own` objects are fully checked, which is why the
  demos use them.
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
include/borrow.h        the annotation macros
tool/main.cpp           command line, FrontendAction, compilation database
tool/Checker.{h,cpp}    pragmas, ASTConsumer, CFG dataflow, diagnostics
tool/Annotations.*      reading annotations from types and decls
tests/run_tests.py      the test runner (make test)
bench/                  generators, timing table (make bench), snapshot.sh
tests/unit/*.c          unit tests with expect-error comments
demos/<name>/           the demo programs and their run fixtures
```
