#!/usr/bin/env python3
"""make bench: time lendle against clang -fsyntax-only on generated inputs.

    run.py [--timeout S] [kind:n ...]

Each lendle / clang run is limited to BENCH_MEM_MB (default 1500) of
address space; a run that hits the cap is reported as OOM, like a timeout.
LENDLE=path overrides the binary (to time an older build).
"""
import os
import resource
import subprocess
import sys
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
LENDLE_BIN = os.environ.get("LENDLE", os.path.join(ROOT, "build", "lendle"))
CLANG = os.path.join(os.path.expanduser("~/.local/opt/llvm-20.1.8"), "bin", "clang")
OUT = os.path.join(ROOT, "build", "bench")
DEFAULT = ["many:500", "straight:100", "straight:400", "straight:1600", "straight:6400",
           "loop:100", "loop:400", "loop:1600", "loop:6400",
           "switch:100", "switch:400", "switch:1600", "switch:6400",
           "wide:100", "wide:400", "wide:1600"]


MEM_LIMIT = int(os.environ.get("BENCH_MEM_MB", "1500")) * 1024 * 1024


def cap_memory():
    resource.setrlimit(resource.RLIMIT_AS, (MEM_LIMIT, MEM_LIMIT))


def timed(cmd, timeout):
    """(seconds, process), or (None, reason) on timeout / memory cap."""
    t = time.perf_counter()
    try:
        p = subprocess.run(cmd, capture_output=True, text=True, timeout=timeout,
                           preexec_fn=cap_memory)
    except subprocess.TimeoutExpired:
        return None, "timeout"
    if p.returncode < 0 or "bad_alloc" in p.stderr or "out of memory" in p.stderr.lower():
        return None, "memory cap"
    return time.perf_counter() - t, p


def main():
    args = sys.argv[1:]
    timeout = 120
    if args[:1] == ["--timeout"]:
        timeout = float(args[1])
        args = args[2:]
    cases = args or DEFAULT
    os.makedirs(OUT, exist_ok=True)
    print(f"{'case':<16}{'lines':>8}{'clang -fsyntax-only':>22}{'lendle':>12}{'ratio':>8}  diagnostics")
    for case in cases:
        kind, n = case.split(":")
        src = os.path.join(OUT, f"{kind}-{n}.c")
        with open(src, "w") as f:
            subprocess.run([sys.executable, os.path.join(ROOT, "bench", "gen.py"), kind, n],
                           stdout=f, check=True)
        lines = sum(1 for _ in open(src))
        tc, pc = timed([CLANG, "-fsyntax-only", "-std=c23", "-D__LENDLE__",
                       "-Wno-unknown-pragmas", "-I" + os.path.join(ROOT, "include"), src], timeout)
        tb, p = timed([LENDLE_BIN, src, "--", "-I" + os.path.join(ROOT, "include")], timeout)
        if tc is None:
            tc = float("nan")
        if tb is None:
            ls_time, ratio = (f">{timeout:.0f}s", "") if p == "timeout" else ("OOM", "")
            diag = "timed out" if p == "timeout" else f"hit {MEM_LIMIT >> 20} MB cap"
        else:
            ls_time, ratio = f"{tb:.2f}s", f"{tb / tc:.1f}x"
            errs = (p.stdout + p.stderr).count(" error: ")
            diag = "clean" if errs == 0 and p.returncode == 0 else f"{errs} errors!"
        print(f"{case:<16}{lines:>8}{tc:>21.2f}s{ls_time:>12}{ratio:>8}  {diag}")
        sys.stdout.flush()


if __name__ == "__main__":
    main()
