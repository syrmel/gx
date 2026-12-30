#!/usr/bin/env python3
"""inigen.py SEED N DIR: N deterministic INI-like texts in DIR/t000.ini ...,
built to reach inih's edges: sections and names near and over 20 and 50
bytes, lines near and over 20 and 200 bytes, BOMs, CRLF, indented
continuations, comments of both kinds, inline comments with and without
white space before them, names without a value, bad sections, NUL bytes."""
import os, random, sys

seed, n, d = int(sys.argv[1]), int(sys.argv[2]), sys.argv[3]
rnd = random.Random(seed)
words = ["a", "key", "name", "user", "parse_error", "x y", "one two", "v=1", "k:v", "tab\there", "semi;colon", "hash#tag", "é", "[x]", "]"]


def word():
    w = rnd.choice(words)
    if rnd.random() < 0.15:
        w = w * rnd.randint(2, 30)
    return w


def length_near(*targets):
    t = rnd.choice(targets)
    return max(0, t + rnd.randint(-3, 3))


def line():
    r = rnd.random()
    ws = rnd.choice(["", "", "", " ", "  ", "\t"])
    if r < 0.12:
        return "[" + ("s" * length_near(5, 20, 50) if rnd.random() < 0.4 else word()) + "]" + rnd.choice(["", " ; c", "x", " # c"])
    if r < 0.17:
        return "[" + word()  # unterminated
    if r < 0.45:
        sep = rnd.choice(["=", ":", " = ", " : ", "=", "  =  "])
        val = word() if rnd.random() < 0.7 else "v" * length_near(8, 19, 20, 199, 200)
        tail = rnd.choice(["", "", " ; comment", ";nocomment", " ;x ; y", "\t; tab comment", " #hash"])
        name = word() if rnd.random() < 0.8 else "n" * length_near(10, 50, 60)
        return ws + name + sep + val + tail
    if r < 0.55:
        return rnd.choice([";", "#"]) + " " + word()
    if r < 0.65:
        return "  " + word() + rnd.choice(["", " ; c"])  # continuation
    if r < 0.72:
        return ws + word()  # name without value
    if r < 0.78:
        return rnd.choice(["", "   ", "\t"])
    if r < 0.82:
        return "=" + word()
    if r < 0.86:
        return "x" * length_near(14, 15, 16, 19, 20, 21, 198, 199, 200, 201, 400)
    if r < 0.88:
        return "k=v\x00w"
    return word() + "=" + word()


for i in range(n):
    out = []
    eol = "\r\n" if rnd.random() < 0.2 else "\n"
    for _ in range(rnd.randint(0, 25)):
        out.append(line() + eol)
    if out and rnd.random() < 0.3 and out[-1].endswith(eol):
        out[-1] = out[-1][: -len(eol)]  # no final newline
    data = "".join(out).encode("utf-8")
    if rnd.random() < 0.1:
        data = b"\xef\xbb\xbf" + data  # a byte order mark
    with open(os.path.join(d, "t%03d.ini" % i), "wb") as f:
        f.write(data)
