#!/bin/sh
# Run lendle on every unit test and demo, once per variant, and write the
# full output to DIR/<file>[.<variant>].txt, for before/after comparisons.
set -e
ROOT=$(cd "$(dirname "$0")/.." && pwd)
DIR=${1:?usage: snapshot.sh DIR}
mkdir -p "$DIR"
cd "$ROOT"
L=${LENDLE:-build/lendle}
ulimit -v 1536000 2>/dev/null || true
for f in tests/unit/*.c tests/gaps/*.c demos/*/*.c; do
  base=$(echo "$f" | tr / _)
  $L "$f" -- -Iinclude > "$DIR/$base.txt" 2>&1 || true
  for v in $(grep -o 'BUG_[A-Z0-9_]*' "$f" | sort -u); do
    $L "$f" -- -Iinclude -D$v > "$DIR/$base.$v.txt" 2>&1 || true
  done
done
ls "$DIR" | wc -l
