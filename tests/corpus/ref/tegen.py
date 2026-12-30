#!/usr/bin/env python3
"""tegen.py SMOKE_C SEED N FILE: expressions for tinyexpr's differential test,
one a line: first every string literal of tinyexpr's own smoke.c (its
expressions among them), then N generated ones: well formed over the whole
grammar and the test's names, mutations of those, runs of characters from the
language's alphabet, number literals at the parser's edges, and nesting at and
past its depth limit."""
import ast, random, re, sys

smoke, seed, n, out = sys.argv[1], int(sys.argv[2]), int(sys.argv[3]), sys.argv[4]
rnd = random.Random(seed)
lines = []

for m in re.finditer(r'"((?:[^"\\\n]|\\.)*)"', open(smoke, encoding="latin-1").read()):
    try:
        s = ast.literal_eval('"' + m.group(1) + '"')
    except Exception:
        continue
    if "\n" not in s:
        lines.append(s)

BUILTIN = {"abs": 1, "acos": 1, "asin": 1, "atan": 1, "atan2": 2, "ceil": 1, "cos": 1, "cosh": 1, "e": 0, "exp": 1,
           "fac": 1, "floor": 1, "ln": 1, "log": 1, "log10": 1, "ncr": 2, "npr": 2, "pi": 0, "pow": 2, "sin": 1,
           "sinh": 1, "sqrt": 1, "tan": 1, "tanh": 1}
FUNCS = dict(BUILTIN)
for p in "fgh":
    for i in range(8):
        FUNCS["%s%d" % (p, i)] = i
BIN = ["+", "-", "*", "/", "^", "%", "==", "!=", "<", "<=", ">", ">=", "&&", "||", ","]


def number():
    r = rnd.random()
    if r < 0.4:
        return str(rnd.randint(0, 20))
    if r < 0.5:
        return "%d.%d" % (rnd.randint(0, 999), rnd.randint(0, 999999))
    if r < 0.62:
        return "%s%se%s%d" % (rnd.randint(0, 99), rnd.choice(["", ".5", "."]), rnd.choice(["", "+", "-"]),
                              rnd.choice([0, 1, 5, 21, 22, 23, 308, 309, 400, 99999999999]))
    if r < 0.7:
        return rnd.choice(["0x", "0X"]) + "".join(rnd.choice("0123456789abcdefABCDEF") for _ in range(rnd.randint(1, 18)))
    if r < 0.8:
        return rnd.choice([".5", "5.", "1e", "1e+", "0x", "0xg", ".", "1..2", "00012", "4294967295", "4294967296",
                           "18446744073709551615", "1" * 40, "0." + "0" * 30 + "1", "300", "170", "171"])
    return str(rnd.randint(0, 70))


def expr(depth):
    r = rnd.random()
    if depth > 5 or r < 0.3:
        return number() if rnd.random() < 0.6 else rnd.choice(["x", "y", "z", "pi", "e", "f0", "g0", "h0", "h0()", "pi ()"])
    if r < 0.55:
        return expr(depth + 1) + rnd.choice(BIN + ["+", "-", "*", "^", "^"]) + expr(depth + 1)
    if r < 0.65:
        return "".join(rnd.choice(["-", "+", "!", "- ", "!-"]) for _ in range(rnd.randint(1, 4))) + expr(depth + 1)
    if r < 0.75:
        return "(" + expr(depth + 1) + ")"
    name = rnd.choice(list(FUNCS))
    k = FUNCS[name]
    if rnd.random() < 0.05:
        k = max(0, k + rnd.choice([-1, 1]))
    if FUNCS[name] == 1 and rnd.random() < 0.3:
        return name + " " + expr(depth + 1)
    if k == 0:
        return name + rnd.choice(["", "()", "( )"])
    return name + "(" + ",".join(expr(depth + 1) for _ in range(k)) + ")"


ALPHABET = ["x", "y", "1", "2", ".", "e", "+", "-", "*", "/", "^", "%", "!", "=", "<", ">", "&", "|", "(", ")", ",",
            " ", "\t", "\r", "pi", "sin", "f2", "g1", "h3", "_", "a", "#", "é", "0x"]


def mutate(s):
    for _ in range(rnd.randint(1, 3)):
        i = rnd.randrange(len(s) + 1)
        k = rnd.randrange(3)
        if k == 0:
            s = s[:i] + s[i + 1:]
        elif k == 1:
            s = s[:i] + rnd.choice(ALPHABET) + s[i:]
        else:
            s = s[:i]
    return s


for _ in range(n):
    r = rnd.random()
    if r < 0.6:
        lines.append(expr(0))
    elif r < 0.85:
        lines.append(mutate(expr(0)))
    else:
        lines.append("".join(rnd.choice(ALPHABET) for _ in range(rnd.randint(0, 20))))
for d in (1, 255, 510, 511, 512, 513, 600):
    lines.append("(" * d + "1" + ")" * d)
    lines.append("-" * d + "x")
    lines.append("sin " * d + "x")
    lines.append("x" + "^x" * d)
    lines.append("2^" + "-" * 3 + "(" * d + "x")

with open(out, "wb") as f:
    f.write(b"".join(line.encode("utf-8") + b"\n" for line in lines))
