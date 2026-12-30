#!/usr/bin/env python3
"""usage: tests/crashfuzz.py SEED > mutant.gx

A mutant of one program of the tree, for tests/crashfuzz.sh: gxc must answer
it with a diagnostic or a result, never a crash, a hang or a sanitizer report.
SEED picks the program (tests/lex, parse, check, run, lib, examples,
coreutils) and one to four mutations, byte level (flip, delete, insert,
duplicate, truncate) or token level (delete, duplicate, swap, replace by
another token of the file or a keyword, a bracket or a quote, wrap a line in
braces), and now and then a depth bomb (thousands of nested brackets, a
very long line, a number too large).
"""
import glob
import os
import random
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DIRS = ["tests/lex", "tests/parse", "tests/check", "tests/run", "lib", "examples", "coreutils", "tests/prov", "tests/marks"]
KW = ("fn struct enum interface impl import pub mut into keep match if else for in while loop break continue "
      "return defer spawn taskgroup select pool lift or none true false type const test assert list slab map "
      "nowait noalloc blocks waits C unsafe as go chan ").split()
PUNCT = list("{}()[]<>,.;:=+-*/%&|^!?~@#$\\\"'`") + ["${", "..", ":=", "==", "!=", "&&", "||", "->", "=>", "<<", ">>", "+%", "-%", "*%", "/*", "//", "?."]
BYTES = [b'"', b"'", b"\\", b"{", b"}", b"${", b"\n", b"\t", b"\r", b"\xff", b"\xc3", b"\xe2\x82", b"\x00", b"\x1b", b"`", b"0x", b"1e", b"..."]


def corpus():
    files = []
    for d in DIRS:
        files += sorted(glob.glob(os.path.join(ROOT, d, "*.gx")))
    return files


def byte_mutation(r, b):
    if not b:
        return b"fn"
    n = len(b)
    k = r.randrange(7)
    i = r.randrange(n)
    if k == 0:
        return b[:i] + bytes([r.randrange(256)]) + b[i + 1 :]
    if k == 1:
        return b[:i] + b[i + r.randrange(1, 21) :]
    if k == 2:
        return b[:i] + r.choice(BYTES) + b[i:]
    if k == 3:
        j = min(n, i + r.randrange(1, 200))
        return b[:j] + b[i:j] + b[j:]
    if k == 4:
        return b[: r.randrange(1, n + 1)]
    if k == 5:
        j = min(n, i + r.randrange(1, 40))
        return b[:i] + bytes(r.randrange(256) for _ in range(j - i)) + b[j:]
    j = r.randrange(n)
    i, j = min(i, j), max(i, j)
    return b[:i] + b[j:] + b[i:j]  # move a block


def tokens(s):
    return re.findall(r"\s+|\w+|\"(?:\\.|[^\"\\\n])*\"|.", s, re.S)


def token_mutation(r, b):
    s = b.decode("utf-8", "replace")
    t = tokens(s)
    if len(t) < 3:
        return b
    k = r.randrange(7)
    i = r.randrange(len(t))
    if k == 0:
        del t[i]
    elif k == 1:
        t.insert(i, t[i])
    elif k == 2 and i + 1 < len(t):
        t[i], t[i + 1] = t[i + 1], t[i]
    elif k == 3:
        t[i] = r.choice(t)
    elif k == 4:
        t[i] = r.choice(KW)
    elif k == 5:
        t.insert(i, r.choice(PUNCT))
    else:  # wrap the line in braces
        lines = "".join(t).split("\n")
        j = r.randrange(len(lines))
        lines[j] = "{" + lines[j] + "}"
        return "\n".join(lines).encode()
    return "".join(t).encode()


def bomb(r, b):
    n = r.choice([100, 1000, 5000, 20000, 50000])
    ch = r.choice(["(", "[", "{", "-", "!", "&", "*", "if x {", "fn(", "list[", "?", "\"${", "a.", "[]", "&mut "])
    s = b.decode("utf-8", "replace")
    i = r.randrange(len(s) + 1)
    k = r.randrange(4)
    if k == 0:
        return (s[:i] + ch * n + s[i:]).encode()
    if k == 1:
        close = {"(": ")", "[": "]", "{": "}"}.get(ch, "")
        return (s[:i] + ch * n + close * n + s[i:]).encode()
    if k == 2:
        return (s[:i] + "9" * n + s[i:]).encode()
    return (s[:i] + "x" * n + s[i:]).encode()


def main():
    seed = int(sys.argv[1])
    r = random.Random(seed)
    files = corpus()
    b = open(r.choice(files), "rb").read()
    for _ in range(r.randrange(1, 5)):
        k = r.random()
        if k < 0.45:
            b = byte_mutation(r, b)
        elif k < 0.9:
            b = token_mutation(r, b)
        else:
            b = bomb(r, b)
    sys.stdout.buffer.write(b)


if __name__ == "__main__":
    main()
