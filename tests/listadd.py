#!/usr/bin/env python3
"""Turns the slices that grow into lists.

usage: listadd.py ROOT GXC [FILE...]   (VERBOSE=1: each edit)

A []T is a view and can't grow (stage C): gxc refuses push and extend on
one, with a note at the declaration to change
("'x' grows: make it a list[T]", "declare it list[T]"). Over the .gx files
of DIRS (or the FILEs) in ROOT, edited in place, to a fixpoint:

- a local's initializer becomes a list: []T{...} -> list[T]{...},
  [a, b] -> list[T]{a, b}; anything else, e, -> list(e) (a new list of
  e's elements: where e was shared, say so in review); so does a []T
  given to a list field or assigned to a list;
- a parameter's or field's type []T or &[]T -> list[T];
- &x given where a list is wanted -> x (x itself becomes a list by its
  own note);
- a list of a function's own returned where a []T was (stage B: a view
  of it can't be) -> x.take(); stored -> x.clone().

Prints the edits made and the errors left (by message), which need a
hand. Exits 1 if any are left.
"""
import os
import re
import subprocess
import sys
from collections import Counter

ROOT, GXC = sys.argv[1], os.path.abspath(sys.argv[2])
DIRS = ["lib", "tests/run", "tests/run/lib", "tests/prov", "examples", "coreutils", "tests/book", "tools"]
ENV = dict(os.environ, GX_ROOT=ROOT)
VERBOSE = os.environ.get("VERBOSE")
DIAG = re.compile(r"^(.+?):(\d+):(\d+): (error|note): (.*)$")


def gx_files():
    if sys.argv[3:]:
        return sys.argv[3:]
    out = []
    for d in DIRS:
        p = os.path.join(ROOT, d)
        if os.path.isdir(p):
            out += sorted(os.path.join(d, f) for f in os.listdir(p) if f.endswith(".gx"))
    return out


def read(f):
    with open(os.path.join(ROOT, f)) as h:
        return h.read()


def write(f, s):
    with open(os.path.join(ROOT, f), "w") as h:
        h.write(s)


def judges(files):
    out = []
    for f in files:
        s = read(f)
        if re.search(r"^fn main\(", s, re.M):
            out.append((f, []))
        if re.search(r'^test "', s, re.M):
            out.append((f, ["-T"]))
        if sys.argv[3:] and not any(o[0] == f for o in out):
            out.append((f, []))  # named: checked as it is (a golden of tests/check)
    return out


def diags(f, args):
    r = subprocess.run([GXC] + args + [f], cwd=ROOT, env=ENV, stdout=subprocess.DEVNULL,
                       stderr=subprocess.PIPE, text=True)
    out = []
    for line in r.stderr.splitlines():
        m = DIAG.match(line)
        if m:
            p = m.group(1)
            if os.path.isabs(p):
                p = os.path.relpath(p, ROOT)
            out.append((os.path.normpath(p), int(m.group(2)), int(m.group(3)), m.group(4), m.group(5)))
    return out


def scan_expr(s, i, ends=",;)}\n"):
    """the end of the expression (or type) written at s[i:]: up to a comma, ;, ) or } outside
    brackets, a newline, or a comment (strings skipped); trailing blanks left out"""
    depth, q, j = 0, None, i
    while j < len(s):
        c = s[j]
        if q:
            if c == "\\":
                j += 1
            elif c == q:
                q = None
        elif c in "\"'`":
            q = c
        elif (c in ends and depth == 0) or c == "\n" or s.startswith("//", j):
            break
        elif c in "([{":
            depth += 1
        elif c in ")]}":
            depth -= 1
        j += 1
    while j > i and s[j - 1] in " \t":
        j -= 1
    return j


def match_bracket(s, i):
    """s[i] == '[': the index of its ']' (strings skipped)"""
    depth, q = 0, None
    while i < len(s):
        c = s[i]
        if q:
            if c == "\\":
                i += 1
            elif c == q:
                q = None
        elif c in "\"'`":
            q = c
        elif c == "[":
            depth += 1
        elif c == "]":
            depth -= 1
            if depth == 0:
                return i
        i += 1
    return -1


def offset(lines, line, col):
    return sum(len(l) for l in lines[:line - 1]) + col - 1


def fix_let(src, line, lt):
    """the let at line: its initializer made a list of type lt (list[T]); the new text, or None"""
    lines = src.splitlines(True)
    text = lines[line - 1]
    m = re.match(r"^(\s*)(mut\s+)?([A-Za-z_][A-Za-z0-9_]*)\s*:=\s*", text)
    if not m:
        return None
    start = offset(lines, line, m.end() + 1)
    return wrap(src, start, lt)


def wrap(src, start, lt):
    """the expression at src[start:] (a []T) made a list"""
    rest = src[start:]
    if rest.startswith(("list[", "list(")):
        return None  # already one (a generic's instances each note it)
    t = re.match(r"\[\]([^{\n]+?)\{", rest)
    if t:  # a literal, perhaps over lines
        return src[:start] + "list[" + t.group(1) + "]{" + rest[t.end():]
    if rest.startswith("[") and not rest.startswith("[]"):
        end = match_bracket(src, start)
        if end < 0 or not lt:
            return None
        return src[:start] + lt + "{" + src[start + 1:end] + "}" + src[end + 1:]
    end = scan_expr(src, start)
    if end == start:
        return None
    return src[:start] + "list(" + src[start:end] + ")" + src[end:]


def fix_type(src, line, col, lt):
    lines = src.splitlines(True)
    i = offset(lines, line, col)
    if not (src.startswith("[]", i) or src.startswith("&[]", i)):
        return None
    return src[:i] + lt + src[scan_expr(src, i, ",;)={}"):]


def fix_suffix(src, line, col, suffix):
    """the identifier (or path) at line:col gets suffix"""
    lines = src.splitlines(True)
    i = offset(lines, line, col)
    m = re.match(r"[A-Za-z_][A-Za-z0-9_.]*", src[i:])
    if not m or src[i + m.end():].startswith(("(", "[")):
        return None
    j = i + m.end()
    return src[:j] + suffix + src[j:]


def fix_amp(src, line, col):
    lines = src.splitlines(True)
    i = offset(lines, line, col)
    return src[:i] + src[i + 1:] if src.startswith("&", i) else None


def plan(ds):
    """edits from one compile's diagnostics: (file, line, col, kind, arg)"""
    out = []
    for f, line, col, kind, msg in ds:
        if kind == "note":
            m = re.match(r"(?:field )?'[^']*' grows: (?:make it a|declare it) (list\[.*?\])(?: \(| *$)", msg + " ")
            if m:
                lt = m.group(1)
                out.append((f, line, col, "let" if msg.find("make it a") >= 0 else "type", lt))
        elif "can't be returned (the list is this function's own)" in msg:
            out.append((f, line, col, "suffix", ".take()"))
        elif re.search(r"a view of the list '[^']*' can't be (stored|pushed|inserted|kept)", msg):
            out.append((f, line, col, "suffix", ".clone()"))
        elif re.match(r"cannot use &(\[\]|list\[).* as list\[", msg):
            out.append((f, line, col, "amp", None))
        elif re.match(r"cannot (use \[\].* as list\[.* for field|assign \[\].* to list\[)", msg):
            m = re.search(r"(list\[.*\])", msg)
            out.append((f, line, col, "wrap", m.group(1).split(" ")[0] if m else None))
    return out


def apply(edits):
    n = 0
    by = {}
    for e in edits:
        by.setdefault(e[0], set()).add(e[1:])
    for f, es in by.items():
        src = read(f)
        for line, col, kind, arg in sorted(es, reverse=True):  # bottom up: positions above stay
            if kind == "let":
                new = fix_let(src, line, arg)
            elif kind == "type":
                new = fix_type(src, line, col, arg)
            elif kind == "wrap":
                lines = src.splitlines(True)
                new = wrap(src, offset(lines, line, col), arg)
            elif kind == "suffix":
                new = fix_suffix(src, line, col, arg)
            else:
                new = fix_amp(src, line, col)
            if new is None or new == src:
                if VERBOSE:
                    print(f"listadd: can't {kind} at {f}:{line}:{col}")
                continue
            src = new
            n += 1
            if VERBOSE:
                print(f"listadd: {kind} {arg or ''} at {f}:{line}:{col}")
        write(f, src)
    return n


def main():
    files = gx_files()
    total, rounds = 0, 0
    while True:
        rounds += 1
        edits, left = [], []
        for f, args in judges(files):
            ds = diags(f, args)
            edits += plan(ds)
            left += [d for d in ds if d[3] == "error"]
        n = apply(edits)
        total += n
        if not n or rounds > 40:
            break
    errs = sorted(set(left))
    print(f"listadd: {total} edits in {rounds} rounds; {len(errs)} errors left")
    tally = Counter(re.sub(r"'[^']*'", "X", re.sub(r"\b[a-z0-9_.]*\[[^\]]*\]|\[\][A-Za-z0-9_.]+", "T", e[4]))[:90]
                    for e in errs)
    for msg, k in tally.most_common():
        print(f"{k:5} {msg}")
    if VERBOSE:
        for e in errs:
            print(f"{e[0]}:{e[1]}:{e[2]}: {e[4]}")
    return 1 if errs else 0


sys.exit(main())
