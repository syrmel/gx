#!/usr/bin/env python3
"""jsmngen.py TESTS_C SEED N DIR: texts for jsmn's differential test in
DIR/t0000.json ...: first every string literal that jsmn's own test/tests.c
passes to parse(), then N generated ones: valid JSON of every shape, and
mutations of it (a byte deleted, inserted or replaced, truncation, brackets
swapped) and runs of characters from JSON's alphabet."""
import ast, os, random, re, sys

tests_c, seed, n, d = sys.argv[1], int(sys.argv[2]), int(sys.argv[3]), sys.argv[4]
rnd = random.Random(seed)
texts = []

# the original's own inputs
src = open(tests_c, encoding="utf-8", errors="replace").read()
for m in re.finditer(r'parse\(\s*((?:"(?:[^"\\]|\\.)*"\s*)+)', src):
    lit = re.findall(r'"((?:[^"\\]|\\.)*)"', m.group(1))
    s = "".join(lit)
    try:
        texts.append(ast.literal_eval('"' + s.replace("\\/", "/") + '"').encode("latin-1", "replace"))
    except Exception:
        pass

STR = ["a", "key", "hello world", "q\\\"uote", "back\\\\slash", "\\u00e9", "\\u12", "\\uZZZZ", "\\u00ff", "\\uFFFF", "\\u09aF", "\\u0g00", "\\u@AF`", "\\u0 00", "tab\\t", "bad\\q", "", "é", "x" * 40]
PRIM = ["0", "-1", "12.5e3", "true", "false", "null", "abc", "tru", "1x", "+", "0x1F", "NaN", "é", "1\x01"]


def value(depth):
    r = rnd.random()
    if depth > 4 or r < 0.3:
        return rnd.choice(PRIM) if rnd.random() < 0.5 else '"' + rnd.choice(STR) + '"'
    if r < 0.65:
        return "[" + ",".join(value(depth + 1) for _ in range(rnd.randint(0, 4))) + "]"
    return "{" + ",".join('"' + rnd.choice(STR) + '"' + rnd.choice([":", " : ", ":"]) + value(depth + 1) for _ in range(rnd.randint(0, 4))) + "}"


def mutate(b):
    if not b:
        return b
    k = rnd.randint(0, 4)
    i = rnd.randrange(len(b))
    ch = bytes([rnd.choice(b'{}[]",: \t\n\\ab1-\x00\xff')])
    if k == 0:
        return b[:i] + b[i + 1:]
    if k == 1:
        return b[:i] + ch + b[i:]
    if k == 2:
        return b[:i] + ch + b[i + 1:]
    if k == 3:
        return b[:i]
    return b.replace(b"[", b"{", 1) if rnd.random() < 0.5 else b.replace(b"}", b"]", 1)


for _ in range(n):
    r = rnd.random()
    if r < 0.4:
        texts.append(value(0).encode("utf-8"))
    elif r < 0.85:
        t = value(0).encode("utf-8")
        for _ in range(rnd.randint(1, 3)):
            t = mutate(t)
        texts.append(t)
    else:
        texts.append(bytes(rnd.choice(b'{}[]",: \n\\ab1-tfn') for _ in range(rnd.randint(0, 24))))

for i, t in enumerate(texts):
    with open(os.path.join(d, "t%04d.json" % i), "wb") as f:
        f.write(t)
