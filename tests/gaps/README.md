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

The status of every case is in the README's "Known gaps" section.
