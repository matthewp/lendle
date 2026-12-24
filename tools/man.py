#!/usr/bin/env python3
"""Make man/lendle.1 (man(7) roff) from the site's manual page.

    tools/man.py            write man/lendle.1
    tools/man.py --check    fail if man/lendle.1 is out of date, or if its
                            OPTIONS don't match `lendle --help`
                            (build/lendle, or LENDLE=path)

site/src/pages/lendle.1.html is the source: the site shows it at /lendle.1
and this turns it into the page `man lendle` shows, so the two say the same
thing. It understands the little HTML that page uses: <h2> sections, <p>
(class=synopsis for the synopsis lines), <dl class=terms> lists, <pre>
examples (raw text, as the site's highlighter takes them) with an optional
<figure><figcaption> file name, and <code>, <b>, <i>, <span>, <a href>
inside text. Anything else is an error, so a new construct gets handled
here rather than garbled.

The date in the .TH line is kept while the rest of the page is unchanged,
and set to today's when it changes.
"""
import datetime
import html
import os
import re
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SRC = os.path.join(ROOT, "site", "src", "pages", "lendle.1.html")
OUT = os.path.join(ROOT, "man", "lendle.1")
SITE = "https://lendle.cgull.org"

INLINE = {"code": "B", "b": "B", "i": "I"}
TOKEN = re.compile(r"<(/?)([a-z0-9]+)((?:\s+[a-z-]+(?:=(?:\"[^\"]*\"|[^\s>]*))?)*)\s*>|([^<]+)", re.S)
TAG = TOKEN
SPACE = re.compile(r"\s*")
ATTR = re.compile(r"([a-z-]+)(?:=(?:\"([^\"]*)\"|([^\s>]*)))?")


def fail(msg):
    sys.exit(f"tools/man.py: {msg}")


def attrs(s):
    return {m.group(1): m.group(2) if m.group(2) is not None else (m.group(3) or "")
            for m in ATTR.finditer(s or "")}


def escape(text, literal):
    """Roff-escape plain text. In literal text (code, bold, examples,
    terms) every '-' is a minus sign, so it can be typed back; in prose
    a '-' between letters stays a hyphen."""
    text = text.replace("\\", "\\e")
    if literal:
        text = text.replace("-", "\\-")
    else:
        text = re.sub(r"(?<![A-Za-z])-|-(?![A-Za-z])", r"\\-", text)
    return text.replace("\u00a0", "\\ ").replace("\u2014", "\\(em") \
        .replace("\u2013", "\\(en").replace("\u2019", "'").replace("\u2018", "`") \
        .replace("\u201c", "\\(lq").replace("\u201d", "\\(rq").replace("\u2026", "...")


class Inline:
    """Text with fonts, collected into roff source with one sentence per
    line (what mandoc's style checks ask for)."""

    def __init__(self, literal=False):
        self.out = []
        self.fonts = ["R"]
        self.literal = literal

    def font(self):
        f = "".join(sorted(set(self.fonts[-1])))
        return {"R": "R", "B": "B", "I": "I", "BI": "BI"}[f]

    def push(self, f):
        cur = self.fonts[-1]
        new = (cur if cur != "R" else "") + f
        self.fonts.append(new)
        self.out.append("\\f" + ("(" if len(self.font()) == 2 else "") + self.font())

    def pop(self):
        self.fonts.pop()
        self.out.append("\\f" + ("(" if len(self.font()) == 2 else "") + self.font())

    def text(self, s):
        lit = self.literal or self.fonts[-1] != "R"
        self.out.append(escape(html.unescape(s), lit))

    def source(self):
        s = re.sub(r"\s+", " ", "".join(self.out)).strip()
        # of font changes in a row, only the last counts
        s = re.sub(r"(\\f[RBI]|\\f\(BI)+(\\f[RBI]|\\f\(BI)", r"\2", s)
        # one sentence per line, and lines of at most 80 bytes
        s = re.sub(r"([.?!])(\\f[RBI])? (?=[A-Z\\])", lambda m: m.group(1) + (m.group(2) or "") + "\n", s)
        lines = []
        for sentence in s.split("\n"):
            line = ""
            for word in re.split(r"(?<!\\) ", sentence.strip()):
                if line and len(line) + 1 + len(word) > 80:
                    lines.append(line)
                    line = word
                else:
                    line = line + " " + word if line else word
            lines.append(line)
        return "\n".join("\\&" + l if l.startswith((".", "'")) else l for l in lines)


def convert(src):
    # <pre> holds raw text (the site highlights it as is): take it whole
    out = [".\\\" Made from site/src/pages/lendle.1.html by tools/man.py; edit that.",
           None,  # .TH, filled in by the caller
           ]
    pos = 0
    section = None
    after_heading = False
    caption = None
    in_dl = False
    n = len(src)
    while pos < n:
        pos = SPACE.match(src, pos).end()
        if pos >= n:
            break
        m = TAG.match(src, pos)
        if not m or m.group(4) is not None:
            fail(f"text outside a block at {src[pos:pos + 40]!r}")
        close, tag, at = m.group(1), m.group(2), attrs(m.group(3))
        pos = m.end()
        if tag == "h2" and not close:
            end = src.index("</h2>", pos)
            section = html.unescape(re.sub(r"<[^>]*>", "", src[pos:end])).strip()
            pos = end + 5
            out.append(".SH " + (f'"{section}"' if " " in section else section))
            after_heading = True
        elif tag == "p" and not close:
            end = src.index("</p>", pos)
            body = src[pos:end]
            pos = end + 4
            if section == "NAME":
                plain = html.unescape(re.sub(r"<[^>]*>", "", body))
                name, desc = plain.split("\u2014", 1)
                out.append(f"{name.strip()} \\- {escape(desc.strip(), False)}")
            elif at.get("class") == "synopsis":
                if not after_heading:
                    out.append(".br")
                out.append(inline(body))
            else:
                if not after_heading:
                    out.append(".PP")
                out.append(inline(body))
            after_heading = False
        elif tag == "dl" and not close:
            in_dl = True
        elif tag == "dl" and close:
            in_dl = False
            after_heading = False
        elif tag == "dt" and not close and in_dl:
            end = src.index("</dt>", pos)
            out.append(".TP")
            out.append(inline(src[pos:end], literal=True))
            pos = end + 5
        elif tag == "dd" and not close and in_dl:
            end = src.index("</dd>", pos)
            out.append(inline(src[pos:end]))
            pos = end + 5
        elif tag == "figure":
            pass
        elif tag == "figcaption" and not close:
            end = src.index("</figcaption>", pos)
            caption = html.unescape(src[pos:end]).strip()
            pos = end + len("</figcaption>")
        elif tag == "pre" and not close:
            end = src.index("</pre>", pos)
            body = src[pos:end].strip("\n")
            pos = end + 6
            if not after_heading:
                out.append(".PP")
            if caption:
                out.append(f"\\fI{escape(caption, True)}\\fR:")
                caption = None
            out.append(".RS 4")
            out.append(".EX")
            for line in body.split("\n"):
                line = escape(html.unescape(line), True)
                if line.startswith((".", "'")):
                    line = "\\&" + line
                out.append(line.rstrip())
            out.append(".EE")
            out.append(".RE")
            after_heading = False
        else:
            fail(f"unexpected <{close}{tag}> at {src[m.start():m.start() + 60]!r}")
    return out


def inline(body, literal=False):
    t = Inline(literal)
    links = []  # (url, the link's text)
    for m in TOKEN.finditer(body):
        close, tag, at, text = m.group(1), m.group(2), m.group(3), m.group(4)
        if text is not None:
            t.text(text)
            for link in links:
                link[1] += html.unescape(text)
        elif tag in INLINE:
            t.pop() if close else t.push(INLINE[tag])
        elif tag == "span":
            pass
        elif tag == "a" and not close:
            url = attrs(at).get("href", "")
            links.append([SITE + url if url.startswith("/") else url, ""])
        elif tag == "a" and close:
            # a link shows its address after its text, unless that's it
            url, shown = links.pop()
            if shown.strip() != url:
                t.out.append(" <" + escape(url, True) + ">")
        else:
            fail(f"unexpected <{close}{tag}> inside text: {body[:60]!r}")
    return t.source()


def generate(date):
    with open(SRC) as f:
        lines = convert(f.read())
    lines[1] = f'.TH LENDLE 1 {date} Lendle "General Commands Manual"'
    return "\n".join(lines) + "\n"


def body(text):
    return re.sub(r"^\.TH .*$", "", text, count=1, flags=re.M)


def help_options():
    lendle = os.environ.get("LENDLE", os.path.join(ROOT, "build", "lendle"))
    out = subprocess.run([lendle, "--help"], capture_output=True, text=True, check=True).stdout
    opts = set()
    if "Options:\n" not in out:
        fail(f"{lendle} --help has no Options: list")
    section = out.split("Options:\n", 1)[1].split("\n\n", 1)[0]
    for line in section.splitlines():
        spec = re.split(r"\s{2,}", line.strip())[0]
        for o in spec.split(", "):
            opts.add(re.match(r"-[-A-Za-z]*", o).group(0))
    return opts


def man_options(text):
    sect = text.split(".SH OPTIONS\n", 1)[1].split("\n.SH ", 1)[0]
    terms = re.findall(r"^\.TP\n(.*)$", sect, flags=re.M)
    opts = set()
    for t in terms:
        plain = re.sub(r"\\f[RBI]|\\f\(BI", "", t).replace("\\-", "-")
        for o in plain.split(", "):
            opts.add(re.match(r"-[-A-Za-z]*", o).group(0))
    return opts


def main():
    old = open(OUT).read() if os.path.exists(OUT) else ""
    m = re.search(r"^\.TH LENDLE 1 (\S+)", old, flags=re.M)
    today = datetime.date.today().isoformat()
    new = generate(m.group(1) if m else today)
    if body(new) != body(old):
        new = generate(today)
    if "--check" in sys.argv[1:]:
        problems = []
        if new != old:
            problems.append("man/lendle.1 is out of date: run tools/man.py")
        h, mo = help_options(), man_options(new)
        if h != mo:
            problems.append(f"lendle --help and the manual's OPTIONS differ: "
                            f"only in --help {sorted(h - mo)}, only in the manual {sorted(mo - h)}")
        for p in problems:
            print(p)
        sys.exit(1 if problems else 0)
    if new != old:
        os.makedirs(os.path.dirname(OUT), exist_ok=True)
        with open(OUT, "w") as f:
            f.write(new)
        print("wrote man/lendle.1")


if __name__ == "__main__":
    main()
