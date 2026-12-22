#!/usr/bin/env python3
"""Run two lendle builds over the test files and compare their output.

    tools/wasm/difftest.py [-j N] [--list] A B [FILE...]

A and B are commands (split on spaces), e.g. build/lendle and
"dist/lendle-wasm32-wasi/lendle-wasm". Each runs as `CMD file -- -Iinclude`
from the repository root, with relative paths, so the outputs can be
compared byte for byte. With no files, it takes tests/unit, tests/gaps and
the demos (and build/matrix, if tools/matrix.py has written it). Exits 1 if any output (or exit status) differs.
"""
import argparse
import concurrent.futures
import glob
import os
import subprocess
import sys
import time

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))


def run(cmd, path):
    t = time.monotonic()
    p = subprocess.run(cmd + [path, "--", "-Iinclude"], cwd=ROOT, capture_output=True, text=True)
    return p.returncode, p.stdout + p.stderr, time.monotonic() - t


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("-j", type=int, default=os.cpu_count() or 2)
    ap.add_argument("a")
    ap.add_argument("b")
    ap.add_argument("files", nargs="*")
    args = ap.parse_args()
    files = args.files or sorted(
        glob.glob("tests/unit/*.c", root_dir=ROOT) + glob.glob("tests/gaps/*.c", root_dir=ROOT) +
        glob.glob("demos/*/*.c", root_dir=ROOT) + glob.glob("build/matrix/*.c", root_dir=ROOT))
    a, b = args.a.split(), args.b.split()
    same = 0
    diffs = []
    ta = tb = 0.0
    times = []
    with concurrent.futures.ThreadPoolExecutor(args.j) as ex:
        jobs = [(f, ex.submit(run, a, f), ex.submit(run, b, f)) for f in files]
        for f, ja, jb in jobs:
            (ra, oa, da), (rb, ob, db) = ja.result(), jb.result()
            ta += da
            tb += db
            times.append((da, db, f))
            if ra == rb and oa == ob:
                same += 1
            else:
                diffs.append(f)
                print(f"DIFF {f} (exit {ra} vs {rb})")
                la, lb = oa.splitlines(), ob.splitlines()
                for x in [l for l in la if l not in lb][:5]:
                    print(f"  - {x}")
                for x in [l for l in lb if l not in la][:5]:
                    print(f"  + {x}")
    print("slowest files (seconds, A then B):")
    for da, db, f in sorted(times, reverse=True)[:10]:
        print(f"  {da:7.2f} {db:7.2f}  {db / da if da else 0:5.1f}x  {f}")
    print(f"{same} of {len(files)} files give the same output; time {ta:.1f} s vs {tb:.1f} s")
    sys.exit(1 if diffs else 0)


if __name__ == "__main__":
    main()
