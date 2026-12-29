#!/usr/bin/env python3
"""lendle test runner.

Unit tests (tests/unit/*.c) and demos (demos/<name>/<name>.c) carry their
expectations as comments, like clang -verify:

    p[0] = 1;   // expect-error: use of moved value 'p'
    free(s);    // expect-error(BUG_UAF): use of 's' after it was freed

A plain `expect-error` belongs to the default build. `expect-error(NAME)`
belongs to the variant built with -DNAME; every NAME mentioned in the file
is a variant, and the checker is run once per variant. Each expected error
must be reported on that line with that text in it, and nothing else may be
reported. Notes are ignored.

Known gaps and false positives (tests/gaps/) are marked so they flip:

    free(p);   // known-gap: double free of 'p'
    free(q);   // known-fp: cannot store a borrowed pointer

`known-gap` is an error Rust gives that lendle doesn't yet: the test passes
while lendle stays silent there and fails once it reports it (then change
the marker to expect-error). `known-fp` is an error lendle reports but
shouldn't: the test passes while it is reported and fails once it isn't
(then delete the marker). Both take (NAME) like expect-error.

Demos also have to build with gcc and clang (-O2, no __LENDLE__), run, and
print what demos/<name>/expected.txt says (stdin from input.txt, arguments
from args.txt, if present).
"""
import os
import re
import resource
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
LENDLE = os.path.join(ROOT, "build", "lendle")
INCLUDE = os.path.join(ROOT, "include")
LLVM = os.path.expanduser("~/.local/opt/llvm-20.1.8")
CLANG = os.environ.get("CLANG", os.path.join(LLVM, "bin", "clang"))
GCC = os.environ.get("GCC", "gcc")
OUT = os.path.join(ROOT, "build", "test-out")

EXPECT_RE = re.compile(r"//\s*(expect-error|known-gap|known-fp)(?:\((\w+)\))?:\s*(.*?)\s*(?=//\s*(?:expect-error|known-gap|known-fp)|$)")
DIAG_RE = re.compile(r"^(.*?):(\d+):(\d+): error: (.*)$")

results = []  # (name, ok, detail)


def record(name, ok, detail=""):
    results.append((name, ok, detail))
    mark = "ok  " if ok else "FAIL"
    print(f"  {mark} {name}" + (f"  -- {detail}" if detail and not ok else ""))
    sys.stdout.flush()


def local_headers(path):
    """Headers next to path that it includes with #include "x.h"."""
    d = os.path.dirname(path)
    out = []
    with open(path) as f:
        for m in re.finditer(r'#\s*include\s+"([^"/]+\.h)"', f.read()):
            h = os.path.join(d, m.group(1))
            if os.path.exists(h):
                out.append(h)
    return out


def expectations(path):
    """{variant or None: [(file, line, text, kind)]}, from path and its local
    headers (a header's errors are expected in the header). kind is
    expect-error, known-gap or known-fp."""
    exp = {None: []}
    for src in [path] + local_headers(path):
        real = os.path.realpath(src)
        with open(src) as f:
            text = f.read()
        for n, line in enumerate(text.splitlines(), 1):
            for m in EXPECT_RE.finditer(line):
                kind, var, msg = m.group(1), m.group(2), m.group(3)
                exp.setdefault(var, []).append((real, n, msg, kind))
        for m in re.finditer(r"#\s*if(?:def)?\s+(?:defined\()?\s*(BUG_\w+)", text):
            exp.setdefault(m.group(1), [])
    return exp


def limit_memory():
    # homelab2 has 3 GB of RAM: a checker bug that blows up must not take
    # the machine down with it (the same cap as make bench)
    mb = int(os.environ.get("TEST_MEM_MB", "1500"))
    resource.setrlimit(resource.RLIMIT_AS, (mb << 20, mb << 20))


def time_limit(path):
    """A file's own time cap (`// time-limit: N` seconds, for the perf
    cases), else the runner's 120 s."""
    try:
        with open(path) as f:
            for line in f:
                m = re.match(r"\s*// time-limit: (\d+)", line)
                if m:
                    return int(m.group(1))
    except OSError:
        pass
    return 120


def lendle_args(path):
    """A file's own lendle options (`// lendle-args: --bounds`)."""
    try:
        with open(path) as f:
            for line in f:
                m = re.match(r"\s*// lendle-args: (.*)$", line)
                if m:
                    return m.group(1).split()
    except OSError:
        pass
    return []


def isystem_args():
    return [a for d in os.environ.get("LENDLE_TEST_ISYSTEM", "").split(os.pathsep) if d
            for a in ("-isystem", d)]


def clang_args(path):
    """A file's own compiler flags (`// clang-args: -include stubs/zlib.h`;
    paths relative to the repository), plus -isystem for each directory in
    LENDLE_TEST_ISYSTEM (a library's headers installed somewhere else)."""
    extra = isystem_args()
    try:
        with open(path) as f:
            for line in f:
                m = re.match(r"\s*// clang-args: (.*)$", line)
                if m:
                    return extra + [a if a.startswith("-") or not os.path.exists(os.path.join(ROOT, a))
                                    else os.path.join(ROOT, a) for a in m.group(1).split()]
    except OSError:
        pass
    return extra


def needs_header(path):
    """The library header a file needs (`// needs-header: zlib.h`), if the
    lendle under test can't find it: such a file is skipped. (Asked of
    lendle, not the compiler: the WebAssembly build sees only the headers
    it carries.)"""
    with open(path) as f:
        for line in f:
            m = re.match(r"\s*// needs-header: (\S+)$", line)
            if m:
                probe = os.path.join(ROOT, "build", "needs-header-probe.c")
                os.makedirs(os.path.dirname(probe), exist_ok=True)
                with open(probe, "w") as out:
                    out.write("#include <%s>\n" % m.group(1))
                p = subprocess.run([LENDLE, probe, "--", *isystem_args()],
                                   capture_output=True, text=True, timeout=120)
                if p.returncode != 0:
                    return m.group(1)
    return None


def run_checker(path, variant):
    args = [LENDLE, path, *lendle_args(path), "--", "-I" + INCLUDE, *clang_args(path)]
    if variant:
        args.append("-D" + variant)
    limit = time_limit(path)
    try:
        p = subprocess.run(args, capture_output=True, text=True, preexec_fn=limit_memory,
                           timeout=limit)
    except subprocess.TimeoutExpired:
        return [("", 0, f"lendle timed out ({limit} s)")], "timeout"
    errs = []
    out = p.stdout + p.stderr
    # running out of memory or crashing is never an expected result
    if p.returncode < 0 or "out of memory" in out.lower() or "bad_alloc" in out:
        errs.append(("", 0, f"lendle failed (exit {p.returncode}): out of memory or crashed"))
    for line in (p.stdout + p.stderr).splitlines():
        m = DIAG_RE.match(line)
        if m:
            errs.append((os.path.realpath(m.group(1)), int(m.group(2)), m.group(4)))
    return errs, p.stdout + p.stderr


def out_of_order(raw, where):
    """Errors come out in source order within each file, whatever order the
    checker found them in (it follows the CFG, which shifts with how system
    headers' macros expand)."""
    last = {}
    for line in raw.splitlines():
        m = DIAG_RE.match(line)
        if not m:
            continue
        f, pos = os.path.realpath(m.group(1)), (int(m.group(2)), int(m.group(3)))
        if f in last and pos < last[f]:
            return [f"{where(f, pos[0])}: reported after {where(f, last[f][0])}: "
                    "errors should come in source order"]
        last[f] = pos
    return []


def verify(path, variant, expected):
    got, raw = run_checker(path, variant)
    missing = []
    unmatched = list(got)
    here = os.path.realpath(path)
    def where(f, line):
        return f"line {line}" if f == here else f"{os.path.basename(f)}:{line}"
    gaps = fps = 0
    for f, line, text, kind in expected:
        hit = next((g for g in unmatched if g[0] == f and g[1] == line and text in g[2]), None)
        if hit:
            unmatched.remove(hit)
        if kind == "expect-error" and not hit:
            missing.append(f"{where(f, line)}: expected '{text}'")
        elif kind == "known-gap":
            gaps += 1
            if hit:
                missing.append(f"{where(f, line)}: known gap '{text}' is now reported: "
                               "change known-gap to expect-error")
        elif kind == "known-fp":
            fps += 1
            if not hit:
                missing.append(f"{where(f, line)}: known false positive '{text}' is gone: "
                               "delete the known-fp marker")
    problems = missing + [f"{where(f, l)}: unexpected '{t}'" for f, l, t in unmatched]
    problems += out_of_order(raw, where)
    real = len(got) - sum(1 for e in expected if e[3] == "known-fp" and
                          any(g[0] == e[0] and g[1] == e[1] and e[2] in g[2] for g in got))
    return problems, raw, real, gaps, fps


def check_file(path, label):
    exp = expectations(path)
    ok_all = True
    for variant in [None] + sorted(v for v in exp if v):
        expected = exp.get(variant, [])
        # the default build's expectations apply to every variant too
        if variant:
            expected = exp[None] + expected
        problems, raw, n, gaps, fps = verify(path, variant, expected)
        name = f"{label} check" + (f" -D{variant}" if variant else " (clean)" if not expected else "")
        if problems:
            ok_all = False
            record(name, False, "; ".join(problems))
            print("\n".join("        " + l for l in raw.splitlines()))
        else:
            extra = ""
            if gaps:
                extra += f", {gaps} known gap{'s' if gaps != 1 else ''}"
            if fps:
                extra += f", {fps} known false positive{'s' if fps != 1 else ''}"
            record(name + (f" [{n} error{'s' if n != 1 else ''} as expected{extra}]" if n
                           else f" [no errors{extra}]"), True)
    return ok_all


def build_and_run(demo_dir, name, cc, ccname):
    src = os.path.join(demo_dir, name + ".c")
    os.makedirs(OUT, exist_ok=True)
    exe = os.path.join(OUT, f"{name}-{ccname}")
    flags = ["-O2", "-Wall", "-Wextra", "-Wno-unknown-pragmas", "-Werror", "-I" + INCLUDE]
    p = subprocess.run([cc, *flags, src, "-o", exe], capture_output=True, text=True)
    if p.returncode != 0:
        record(f"{name} build ({ccname})", False, p.stderr.strip()[:2000])
        return
    stdin = None
    inp = os.path.join(demo_dir, "input.txt")
    if os.path.exists(inp):
        stdin = open(inp, "rb").read()
    args = []
    argf = os.path.join(demo_dir, "args.txt")
    if os.path.exists(argf):
        args = open(argf).read().split()
    r = subprocess.run([exe, *args], input=stdin, capture_output=True, timeout=10)
    want = open(os.path.join(demo_dir, "expected.txt"), "rb").read()
    if r.returncode != 0 or r.stdout != want:
        record(f"{name} run ({ccname})", False,
               f"exit {r.returncode}, output:\n{r.stdout.decode(errors='replace')}")
    else:
        record(f"{name} build+run ({ccname})", True)


STRIP = [
    (r'#include\s+"lendle\.h"\s*\n', ""),
    (r"#pragma\s+lendle\s+\w+(\s*\(\s*\w+\s*\))?\s*\n", ""),
    (r"\bLT\(\s*(\w+)\s*,[^)]*\)", r"\1"),
    (r"\blifetimes\([^)]*\)\s*", ""),
    (r"\b(ref|mut)\(\s*\w+\s*\)\s?", ""),
    (r"\bown\b\s?", ""),
    (r"\buninit\b\s?", ""),
    (r"\bclear\b\s?", ""),
    (r"\bslice(?:_impl)?\([^)]*\)\s?", ""),
    (r"\bregion_mark\b\s*", ""),
    (r"\bregion_release\b\s*", ""),
    (r"\b(unsafe|unchecked)\b[ \t]*", ""),
]


def same_code(demo_dir, name, src=None):
    """Annotated vs annotation-free source: identical machine code."""
    src = src or os.path.join(demo_dir, name + ".c")
    text = open(src).read()
    for pat, rep in STRIP:
        text = re.sub(pat, rep, text)
    os.makedirs(OUT, exist_ok=True)
    plain = os.path.join(OUT, os.path.basename(name) + "-plain.c")
    open(plain, "w").write(text)
    ok = True
    for cc, ccname in [(GCC, "gcc"), (CLANG, "clang")]:
        dis = []
        for s, tag in [(src, "annotated"), (plain, "plain")]:
            obj = os.path.join(OUT, f"{os.path.basename(name)}-{tag}-{ccname}.o")
            subprocess.run([cc, "-O2", "-c", "-Wno-unknown-pragmas", "-I" + INCLUDE,
                            "-I" + demo_dir, s, "-o", obj], check=True)
            d = subprocess.run(["objdump", "-d", "--no-show-raw-insn", obj],
                               capture_output=True, text=True, check=True).stdout
            dis.append("\n".join(d.splitlines()[2:]))  # drop the file name line
        same = dis[0] == dis[1]
        ok &= same
        record(f"{name} objdump -d identical, annotated vs stripped ({ccname}, "
               f"{len(dis[0].splitlines())} lines)", same)
    return ok


# Unit tests that also have to build without lendle (the unsafe macro and
# #pragma lendle unsafe(file) must vanish) and give the same machine code
# as their annotation-free text.
NORMAL_BUILD = ["unsafe_levels.c", "headers.c", "slices.c", "heartbleed.c"]


def normal_build(path):
    name = os.path.basename(path)[:-2]
    os.makedirs(OUT, exist_ok=True)
    for cc, ccname in [(GCC, "gcc"), (CLANG, "clang")]:
        obj = os.path.join(OUT, f"{name}-{ccname}.o")
        # (gcc's own use-after-free warning sees some of the planted bugs)
        extra = ["-Wno-use-after-free"] if ccname == "gcc" else []
        p = subprocess.run([cc, "-std=gnu17", "-O2", "-Wall", "-Wextra", "-Wno-unknown-pragmas",
                            *extra, "-Werror", "-I" + INCLUDE, "-c", path, "-o", obj],
                           capture_output=True, text=True)
        record(f"unit/{name}.c builds without lendle ({ccname})", p.returncode == 0,
               p.stderr.strip()[:1000])
    same_code(os.path.dirname(path), "unit/" + name, path)


# The C checker core checks itself: every file (checked by default, with
# its headers) must pass with no diagnostics at all, bounds included, and
# none may opt out with `#pragma lendle unsafe(file)`, unsafe functions or
# `#pragma lendle no_bounds`. The unsafe blocks are counted so a new one
# can't slip in without README's justification.
UNSAFE_BUDGET = 2  # both in core/arena.c; see README "Self-check"


def self_check():
    core = os.path.join(ROOT, "core")
    files = sorted(f for f in os.listdir(core) if f.endswith((".c", ".h")))
    blocks = 0
    for f in files:
        path = os.path.join(core, f)
        with open(path) as fh:
            src = fh.read()
        code = re.sub(r"//[^\n]*|/\*.*?\*/", "", src, flags=re.S)
        blocks += len(re.findall(r"\b(?:unsafe|unchecked)\s*\{", code))
        if re.search(r"#\s*pragma\s+lendle\s+unsafe", code):
            record("self/" + f, False, "opts out with #pragma lendle unsafe(file)")
            continue
        if re.search(r"\b(?:unsafe|unchecked)\b(?!\s*\{)", code):
            record("self/" + f, False, "has an unsafe function")
            continue
        if re.search(r"#\s*pragma\s+lendle\s+no_bounds", code):
            record("self/" + f, False, "turns bounds checking off (#pragma lendle no_bounds)")
            continue
        if not f.endswith(".c"):
            record("self/" + f, True)
            continue
        p = subprocess.run([LENDLE, path, "--", "-I" + INCLUDE, "-I" + core],
                           capture_output=True, text=True, preexec_fn=limit_memory, timeout=120)
        out = p.stdout + p.stderr
        diags = [l for l in out.splitlines() if re.search(r": (error|warning): ", l)]
        record("self/" + f, p.returncode == 0 and not diags,
               "; ".join(diags[:3]) or out.strip()[:300])
    record(f"self: {blocks} unsafe blocks (budget {UNSAFE_BUDGET})",
           blocks <= UNSAFE_BUDGET)


def cli_check():
    """The command line: --help and --version on stdout with status 0,
    usage errors on stderr with status 2, and the manual in step."""
    def run(*args):
        return subprocess.run([LENDLE, *args], capture_output=True, text=True, timeout=60)
    p = run("--version")
    record("cli/--version", p.returncode == 0 and not p.stderr
           and re.fullmatch(r"(\d+\.\d+\.\d+\S*|dev\S*)\n", p.stdout),
           repr(p.stdout + p.stderr))
    for flag in ("--help", "-h"):
        p = run(flag)
        record(f"cli/{flag}", p.returncode == 0 and not p.stderr
               and p.stdout.startswith("lendle: ") and "--version" in p.stdout,
               repr(p.stdout[:200] + p.stderr))
    for args in ([], ["-Wall", "x.c"], ["-D"], ["--nope"]):
        p = run(*args)
        record(f"cli/usage {' '.join(args) or '(none)'}", p.returncode == 2 and not p.stdout
               and "usage: lendle" in p.stderr and "lendle --help" in p.stderr,
               f"exit {p.returncode}: {p.stdout + p.stderr!r}")
    p = subprocess.run([sys.executable, os.path.join(ROOT, "tools", "man.py"), "--check"],
                       capture_output=True, text=True, env={**os.environ, "LENDLE": LENDLE})
    record("cli/man page matches lendle.1.html and --help", p.returncode == 0,
           (p.stdout + p.stderr).strip())
    if subprocess.run(["sh", "-c", "command -v groff"], capture_output=True).returncode == 0:
        p = subprocess.run(["groff", "-man", "-ww", "-z", os.path.join(ROOT, "man", "lendle.1")],
                           capture_output=True, text=True)
        record("cli/man page lints (groff)", p.returncode == 0 and not p.stderr, p.stderr.strip())


def main():
    if not os.path.exists(LENDLE):
        sys.exit("build lendle first (make)")
    only = sys.argv[1:]
    print("unit tests")
    unit = os.path.join(ROOT, "tests", "unit")
    for f in sorted(os.listdir(unit)):
        if f.endswith(".c") and (not only or any(o in f for o in only)):
            check_file(os.path.join(unit, f), "unit/" + f)
            if f in NORMAL_BUILD:
                normal_build(os.path.join(unit, f))
    # The cases from the soundness-gap hunt against rustc (tests/gaps/README.md)
    gapdir = os.path.join(ROOT, "tests", "gaps")
    gapfiles = sorted(f for f in os.listdir(gapdir) if f.endswith(".c")
                      and (not only or "gaps" in only or any(o in f for o in only)))
    if gapfiles:
        print("gap cases (tests/gaps)")
    for f in gapfiles:
        check_file(os.path.join(gapdir, f), "gaps/" + f)
    # The stub headers (stubs/), on code that uses the library, where its
    # own header is installed
    stubdir = os.path.join(ROOT, "tests", "stubs")
    stubfiles = sorted(f for f in os.listdir(stubdir) if f.endswith(".c")
                       and (not only or "stubs" in only or any(o in f for o in only)))
    if stubfiles:
        print("stub headers (stubs/)")
    for f in stubfiles:
        missing = needs_header(os.path.join(stubdir, f))
        if missing:
            record(f"stubs/{f} [skipped: no <{missing}>]", True)
        else:
            check_file(os.path.join(stubdir, f), "stubs/" + f)
    # The primitive x place-kind matrix (tools/matrix.py, docs/core.md)
    if not only or "matrix" in only:
        mdir = os.path.join(ROOT, "build", "matrix")
        subprocess.run([sys.executable, os.path.join(ROOT, "tools", "matrix.py"), "--out", mdir],
                       check=True, capture_output=True)
        print("matrix cells (tools/matrix.py)")
        for f in sorted(os.listdir(mdir)):
            if f.endswith(".c"):
                check_file(os.path.join(mdir, f), "matrix/" + f)
    demos = os.path.join(ROOT, "demos")
    for name in sorted(os.listdir(demos)):
        d = os.path.join(demos, name)
        if not os.path.isdir(d) or (only and name not in only):
            continue
        print(f"demo {name}")
        build_and_run(d, name, GCC, "gcc")
        build_and_run(d, name, CLANG, "clang")
        check_file(os.path.join(d, name + ".c"), name)
        if os.path.exists(os.path.join(d, "same-code")):
            same_code(d, name)
    if not only or "cli" in only:
        print("command line (cli)")
        cli_check()
    if not only or "self" in only:
        print("self-check (core/)")
        self_check()
    passed = sum(1 for r in results if r[1])
    failed = len(results) - passed
    print(f"\n{passed} passed, {failed} failed")
    sys.exit(1 if failed else 0)


if __name__ == "__main__":
    main()
