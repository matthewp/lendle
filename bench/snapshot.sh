#!/bin/sh
# Run bc-check on every unit test and demo, once per variant, and write the
# full output to DIR/<file>[.<variant>].txt, for before/after comparisons.
set -e
ROOT=$(cd "$(dirname "$0")/.." && pwd)
DIR=${1:?usage: snapshot.sh DIR}
mkdir -p "$DIR"
cd "$ROOT"
for f in tests/unit/*.c demos/*/*.c; do
  base=$(echo "$f" | tr / _)
  build/bc-check "$f" -- -Iinclude > "$DIR/$base.txt" 2>&1 || true
  for v in $(grep -o 'BUG_[A-Z0-9_]*' "$f" | sort -u); do
    build/bc-check "$f" -- -Iinclude -D$v > "$DIR/$base.$v.txt" 2>&1 || true
  done
done
ls "$DIR" | wc -l
