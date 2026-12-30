#!/bin/sh
# make check-markdown: lib/markdown.gx against the CommonMark spec's own
# examples (spec.json of the version in SPEC_VERSION, fetched once and kept in
# $XDG_CACHE_HOME/gx, not vendored; MD_SPEC=FILE uses a file).
# The scope is the core: raw HTML, link reference definitions and the named
# entities are not built, so the examples that need them are listed in
# tests/markdown.known and must fail; an example outside the list that fails,
# or one in it that passes, fails the check. Prints the count per section.
# MD_LIST=1 prints each failing example not known; MD_UPDATE=1 rewrites the list.
set -eu
here=$(pwd)
version=${SPEC_VERSION:-0.31.2}
cache=${XDG_CACHE_HOME:-$HOME/.cache}/gx
spec=${MD_SPEC:-$cache/commonmark-$version.json}
known=tests/markdown.known
command -v python3 > /dev/null || { echo "check-markdown: needs python3" >&2; exit 1; }
if [ ! -f "$spec" ]; then
	mkdir -p "$cache"
	command -v curl > /dev/null || { echo "check-markdown: needs curl to fetch the spec, or MD_SPEC=FILE" >&2; exit 1; }
	curl -fsSL -o "$spec.part" "https://spec.commonmark.org/$version/spec.json" || { echo "check-markdown: cannot fetch the CommonMark spec examples" >&2; exit 1; }
	mv "$spec.part" "$spec"
fi
tmp=$(mktemp -d)
t=${TMPDIR:-/tmp} # macOS ends it in /
case $tmp in /tmp/*|"${t%/}"/*) ;; *) echo "FAIL: markdown: odd mktemp dir $tmp" >&2; exit 1 ;; esac
trap 'rm -rf "$tmp"' EXIT
sh tools/gx -o "$tmp/gmd" examples/gmd/gmd.gx || { echo "FAIL: markdown: build" >&2; exit 1; }
python3 -I - "$spec" "$tmp/gmd" "$known" "${MD_LIST:-}" "${MD_UPDATE:-}" <<'PY'
import json, subprocess, sys, collections
spec, exe, known_file, lst, update = sys.argv[1:6]
examples = json.load(open(spec))
try:
    known = {int(l.split()[0]) for l in open(known_file) if l.strip() and not l.startswith("#")}
except FileNotFoundError:
    known = set()
fails, bysec = [], collections.OrderedDict()
for e in examples:
    try:
        r = subprocess.run([exe], input=e["markdown"].encode(), capture_output=True, timeout=10)
        got = r.stdout.decode(errors="replace") if r.returncode == 0 else "<exit %d>" % r.returncode
    except subprocess.TimeoutExpired:
        got = "<timeout>"
    ok = got == e["html"]
    s = bysec.setdefault(e["section"], [0, 0])
    s[0] += ok; s[1] += 1
    if not ok: fails.append(e)
failed = {e["example"] for e in fails}
import re
def reason(e):
    md = e["markdown"]
    if e["section"] == "HTML blocks" or re.search(r"<[A-Za-z!?/]", md): return "raw HTML"
    if re.search(r"\]:", md) or e["section"] == "Link reference definitions": return "reference link"
    return "other"
if update == "1":
    byn = {e["example"]: e for e in examples}
    with open(known_file, "w") as f:
        f.write("# CommonMark examples lib/markdown.gx is known not to pass, and why (make check-markdown MD_UPDATE=1).\n")
        f.write("# The scope is the core: no raw HTML, no link reference definitions. 'other' should not appear.\n")
        for n in sorted(failed): f.write("%d %s\n" % (n, reason(byn[n])))
    c = collections.Counter(reason(byn[n]) for n in failed)
    print("check-markdown: wrote %d known failures: %s" % (len(failed), dict(c))); sys.exit(0)
for name, (p, t) in bysec.items():
    print("  %-34s %3d / %3d" % (name, p, t))
tot = sum(t for p, t in bysec.values()); ok = sum(p for p, t in bysec.values())
print("check-markdown: %d of %d examples pass; %d known failures, all outside the core (raw HTML, reference links)" % (ok, tot, len(known)))
if any(l.split()[1:] == ["other"] for l in open(known_file) if l.strip() and not l.startswith("#")):
    print("FAIL: markdown: a known failure is neither raw HTML nor a reference link", file=sys.stderr); sys.exit(1)
new = sorted(failed - known); fixed = sorted(known - failed)
if lst:
    for e in fails:
        if e["example"] in new:
            print("--- example %d (%s)\n%r\nwant %r\ngot  %r" % (e["example"], e["section"], e["markdown"], e["html"], subprocess.run([exe], input=e["markdown"].encode(), capture_output=True).stdout.decode(errors="replace")))
if new:
    print("FAIL: markdown: %d examples fail that are not known: %s" % (len(new), " ".join(map(str, new[:30]))), file=sys.stderr); sys.exit(1)
if fixed:
    print("FAIL: markdown: %d known failures now pass (remove them from %s, or MD_UPDATE=1): %s" % (len(fixed), known_file, " ".join(map(str, fixed[:30]))), file=sys.stderr); sys.exit(1)
PY

# The edge, after self-organized criticality (TESTING 3): the verdict of a
# parser flips where a single structure character changes meaning, so mutate
# those. Real documents, one change at a time (a *, _, `, [, ], (, ), <, >, -,
# #, a tab, a space, a line break, deleted, doubled or swapped for another);
# every output must be well-formed HTML (tags balanced, in order), the run
# must end in time, with status 0. Then the shapes made to make parsers
# quadratic or deep, at sizes where that shows: nested brackets, emphasis
# openers, backtick runs, quotes and lists inside each other, one long line.
# N= mutants per file (default 200), SEED=.
python3 -I - "$tmp/gmd" "${N:-200}" "${SEED:-1}" docs/CONCEPTS.md docs/GUIDE.md docs/SPEC.md README.md <<'PY'
import sys, random, subprocess, time, re
from html.parser import HTMLParser
exe, n, seed = sys.argv[1], int(sys.argv[2]), int(sys.argv[3])
files = sys.argv[4:]
random.seed(seed)
VOID = {"br", "hr", "img"}
class Check(HTMLParser):
    def __init__(self):
        super().__init__(); self.stack = []; self.bad = None
    def handle_starttag(self, tag, attrs):
        if tag not in VOID: self.stack.append(tag)
    def handle_startendtag(self, tag, attrs): pass
    def handle_endtag(self, tag):
        if not self.stack or self.stack.pop() != tag: self.bad = "unbalanced </%s>" % tag
def run(text, limit=10):
    t0 = time.time()
    try:
        r = subprocess.run([exe], input=text.encode(), capture_output=True, timeout=limit)
    except subprocess.TimeoutExpired:
        return None, "timeout (%ds)" % limit, limit
    dt = time.time() - t0
    if r.returncode != 0: return None, "exit %d: %s" % (r.returncode, r.stderr.decode(errors="replace")[:200]), dt
    return r.stdout.decode(errors="replace"), None, dt
def wellformed(html):
    c = Check(); c.feed(html); c.close()
    return c.bad or ("unclosed <%s>" % c.stack[-1] if c.stack else None)
SPECIAL = "*_`[]()<>-#\t \n!\\&+=~|:"
fails = []
cases = 0
for f in files:
    text = open(f).read()
    # a window of the document: the structure is local, and each run is fast
    lines = text.split("\n")
    for i in range(n):
        a = random.randrange(0, max(1, len(lines) - 60))
        chunk = "\n".join(lines[a:a + 60])
        spots = [k for k, ch in enumerate(chunk) if ch in SPECIAL]
        if not spots: continue
        k = random.choice(spots)
        op = random.choice(("delete", "double", "swap"))
        if op == "delete": m = chunk[:k] + chunk[k + 1:]
        elif op == "double": m = chunk[:k] + chunk[k] + chunk[k:]
        else: m = chunk[:k] + random.choice(SPECIAL) + chunk[k + 1:]
        out, err, dt = run(m)
        cases += 1
        if err is None:
            err = wellformed(out)
        if err is None and dt > 2: err = "slow: %.1fs" % dt
        if err: fails.append((f, a, k, op, err, m))
if cases == 0: fails.append(("mutants", 0, 0, "none", "no mutant was run (%d asked for, %d documents)" % (n, len(files)), ""))
print("check-markdown: %d single-character mutants of %d documents, all well-formed HTML and prompt" % (cases, len(files)) if not fails else "")
shapes = {
    "nested brackets": "[" * 20000 + "a" + "](x)" * 1 + "]" * 20000,
    "emphasis openers": "*a " * 50000,
    "alternating * and _": "*_" * 30000,
    "closers only": "a* " * 50000,
    "backtick runs": "".join("`" * i + " " for i in range(1, 400)),
    "unmatched backticks": "` " * 50000,
    "nested quotes": "> " * 5000 + "x",
    "nested lists": "".join("  " * i + "- a\n" for i in range(1500)),
    "one long line": "word " * 200000,
    "many links": "[a](b) " * 30000,
    "images in links": "[![a](b)](c) " * 20000,
    "many paragraphs": "para\n\n" * 100000,
    "deep emphasis": "*a **a " * 6000 + "b" + "** a*" * 6000,
}
for name, text in shapes.items():
    out, err, dt = run(text, 20)
    if err is None:
        err = wellformed(out)
    if err is None and dt > 5: err = "slow: %.1fs" % dt
    cases += 1
    if err: fails.append((name, 0, 0, "shape", err, text[:200]))
if not fails:
    print("check-markdown: %d shapes made to be quadratic or deep, each prompt and well-formed" % len(shapes))
for f, a, k, op, err, m in fails[:10]:
    print("FAIL: markdown: %s (line %d, char %d, %s): %s" % (f, a, k, op, err), file=sys.stderr)
    open("fuzz-failures/markdown-%s-%d-%d.md" % (re.sub(r"\W", "_", f), a, k), "w").write(m)
sys.exit(1 if fails else 0)
PY
