#!/usr/bin/env python3
"""Checks the examples on the site against lendle.

Every <figure> listing on a page (its <figcaption> is the file name) is
written to a scratch directory, with include/ from the repo next to it.
Then each terminal block that runs lendle on one of those files is run
for real and its output compared with what the page shows. A block with
nothing under the command must pass: no output, exit status 0.

    python3 examples.py [src/pages/*.html]

Run from site/ after `make` in the repo. Exits 1 if anything differs.
"""
import difflib, glob, os, re, shutil, subprocess, sys, tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
LENDLE = os.path.join(HERE, '..', 'build', 'lendle')
INCLUDE = os.path.join(HERE, '..', 'include')
FIGURE = re.compile(r'<figcaption>([^<]+)</figcaption>\s*<pre>\n(.*?)</pre>', re.S)
TERMINAL = re.compile(r'<pre class="?terminal[^>]*>\n(.*?)</pre>', re.S)

def check(page):
    bad = 0
    html = open(page).read()
    d = tempfile.mkdtemp(prefix='lendle-site-')
    try:
        os.symlink(os.path.abspath(INCLUDE), os.path.join(d, 'include'))
        files = set()
        for m in FIGURE.finditer(html):
            name = m.group(1).strip()
            files.add(name)
            with open(os.path.join(d, name), 'w') as f:
                f.write(m.group(2))
        for m in TERMINAL.finditer(html):
            first, _, shown = m.group(1).partition('\n')
            cmd = first[2:].split()
            if len(cmd) < 2 or cmd[0] != 'lendle' or cmd[1] not in files:
                continue  # a command with no listing on the page
            # The same caps as the test suite: 1.5 GB, 120 s.
            r = subprocess.run(['bash', '-c', 'ulimit -v 1500000; cd "$0" && exec timeout 120 "$@"',
                                d, os.path.abspath(LENDLE)] + cmd[1:],
                               capture_output=True, text=True)
            out = (r.stdout + r.stderr).replace(d + '/', '')
            passes = shown.strip() == ''
            if out != shown or (r.returncode == 0) != passes:
                bad += 1
                print(f'{page}: differs: {first} (exit {r.returncode})')
                sys.stdout.writelines(difflib.unified_diff(
                    shown.splitlines(True), out.splitlines(True), 'page', 'lendle'))
            else:
                print(f'{page}: ok: {first}')
    finally:
        shutil.rmtree(d)
    return bad

pages = sys.argv[1:] or sorted(glob.glob(os.path.join(HERE, 'src', 'pages', '*.html')))
sys.exit(1 if sum(check(p) for p in pages) else 0)
