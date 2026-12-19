# Gap cases: C that Rust rejects

These 39 files come from an adversarial hunt (2026-12-19, at commit
685a072) for C programs that rustc would reject at compile time but lendle
accepted. Each has a Rust twin in the original report
(`lendle-rust-gaps.md`); the file names keep the report's numbering:

* `hNN_*`: holes (lendle was silent where Rust rejects);
* `kNN_*`: gaps already listed under "What is not checked" in the README;
* `d01_*`: by design (an `unsafe` function's signature is trusted);
* `fNN_*`: false positives (lendle rejected correct code).

`make test` runs them like the unit tests, with two extra markers that
flip when the checker changes:

* `// known-gap: <text>`: Rust rejects this line and lendle doesn't yet.
  The test fails as soon as lendle reports it; then change the marker to
  `expect-error`.
* `// known-fp: <text>`: lendle reports this but shouldn't. The test fails
  once it stops; then delete the marker.

Status (2026-12-19): all three false positives are fixed (`f01`-`f03`
are clean), and so are the holes `h01`-`h04`, `h06`-`h12`, `h14`-`h17`,
`h19`, `h20`, `h25`-`h29` and `k02`. Partly fixed: `h05` (not d),
`h13` (not b), `h18` (a only). Still open: `h21`-`h24`, `k01`, `k03`-`k06`.
The top-level README's "Known gaps from the Rust review" says why for
each.
