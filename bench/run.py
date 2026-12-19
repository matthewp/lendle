#!/usr/bin/env python3
"""make bench: time bc-check against clang -fsyntax-only on generated inputs.

    run.py [--timeout S] [kind:n ...]
"""
import os
import subprocess
import sys
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BC = os.environ.get("BCCHECK", os.path.join(ROOT, "build", "bc-check"))
CLANG = os.path.join(os.path.expanduser("~/.local/opt/llvm-20.1.8"), "bin", "clang")
OUT = os.path.join(ROOT, "build", "bench")
DEFAULT = ["many:500", "straight:100", "straight:400", "straight:1600", "straight:6400",
           "loop:100", "loop:400", "loop:1600", "loop:6400",
           "switch:100", "switch:400", "switch:1600", "switch:6400"]


def timed(cmd, timeout):
    t = time.perf_counter()
    try:
        p = subprocess.run(cmd, capture_output=True, text=True, timeout=timeout)
    except subprocess.TimeoutExpired:
        return None, None
    return time.perf_counter() - t, p


def main():
    args = sys.argv[1:]
    timeout = 120
    if args[:1] == ["--timeout"]:
        timeout = float(args[1])
        args = args[2:]
    cases = args or DEFAULT
    os.makedirs(OUT, exist_ok=True)
    print(f"{'case':<16}{'lines':>8}{'clang -fsyntax-only':>22}{'bc-check':>12}{'ratio':>8}  diagnostics")
    for case in cases:
        kind, n = case.split(":")
        src = os.path.join(OUT, f"{kind}-{n}.c")
        with open(src, "w") as f:
            subprocess.run([sys.executable, os.path.join(ROOT, "bench", "gen.py"), kind, n],
                           stdout=f, check=True)
        lines = sum(1 for _ in open(src))
        tc, _ = timed([CLANG, "-fsyntax-only", "-std=c23", "-D__BORROWCK__",
                       "-Wno-unknown-pragmas", "-I" + os.path.join(ROOT, "include"), src], timeout)
        tb, p = timed([BC, src, "--", "-I" + os.path.join(ROOT, "include")], timeout)
        if tb is None:
            bcs, ratio, diag = f">{timeout:.0f}s", "", "timed out"
        else:
            bcs, ratio = f"{tb:.2f}s", f"{tb / tc:.1f}x"
            errs = (p.stdout + p.stderr).count(" error: ")
            diag = "clean" if errs == 0 and p.returncode == 0 else f"{errs} errors!"
        print(f"{case:<16}{lines:>8}{tc:>21.2f}s{bcs:>12}{ratio:>8}  {diag}")
        sys.stdout.flush()


if __name__ == "__main__":
    main()
