#!/usr/bin/env python3
"""picogen.py TEST_C SEED N OUT: inputs for picohttpparser's differential
test, as records (ref/pico_dump.c) in OUT: first every string literal that the
original's own test.c passes to a parser or the chunked decoder, then N
generated ones of each kind: valid requests, responses, header blocks and
chunked bodies, their mutations, truncations, and last_len at splits. last_len
is never past the end (the original reads out of bounds there)."""
import ast, random, re, sys

test_c, seed, n, out = sys.argv[1], int(sys.argv[2]), int(sys.argv[3]), sys.argv[4]
rnd = random.Random(seed)
recs = []
CAPS = [0, 1, 2, 4, 64]


def rec(mode, data, a=0, cap=4, consume=0):
    recs.append(b"%s %d %d %d %d\n" % (mode.encode(), a, cap, consume, len(data)) + data + b"\n")


LIT = r'"(?:[^"\\\n]|\\.)*"'


def lit(s):
    return b"".join(ast.literal_eval("b" + m) for m in re.findall(LIT, s))


# the original's own inputs
src = open(test_c, encoding="latin-1").read()
mode, own = None, 0
for line in src.split("\n"):
    f = re.match(r"static void test_(request|response|headers|chunked|chunked_consume_trailer|chunked_leftdata)\(", line)
    if f:
        mode = {"request": "req", "response": "resp", "headers": "hdrs"}.get(f.group(1), "chunk")
    m = re.match(r"\s*PARSE\(\s*((?:%s\s*)+)," % LIT, line)
    if m and mode in ("req", "resp", "hdrs"):
        d = lit(m.group(1))
        for last in {0, max(len(d) - 1, 0), len(d) // 2}:
            rec(mode, d, last)
        own += 1
    if re.search(r"(chunked_test_runners\[i\]|test_chunked_failure)\(", line):
        s = re.findall(LIT, line)
        if s:
            d = lit(s[0])
            for step in (0, 1, 3):
                for consume in (0, 1):
                    rec("chunk", d, step, 0, consume)
            own += 1
if own < 40:
    sys.exit("picogen: only %d inputs found in %s" % (own, test_c))

SPECIAL = [0, 1, 9, 10, 13, 31, 32, 33, 34, 44, 47, 58, 59, 123, 124, 125, 126, 127, 128, 160, 255, 48, 49, 57, 72, 97]
TOKEN = b"abcdefgHIJKLM0123456789!#$%&'*+-.^_`|~"


def token():
    return bytes(rnd.choice(TOKEN) for _ in range(rnd.randint(1, 12)))


def text():
    n = rnd.choice([0, 1, 3, 7, 8, 9, 15, 16, 17, 40])
    return bytes(rnd.choice([rnd.randint(32, 126), 32, 9, rnd.randint(128, 255)]) if rnd.random() < 0.3 else rnd.randint(33, 126) for _ in range(n))


def eol():
    return b"\r\n" if rnd.random() < 0.85 else b"\n"


def headers():
    out = b""
    for i in range(rnd.choice([0, 1, 1, 2, 3, 5, 7])):
        if i and rnd.random() < 0.15:
            out += rnd.choice([b" ", b"\t", b"  \t"]) + text() + eol()
        else:
            out += token() + b":" + rnd.choice([b"", b" ", b"  ", b" \t"]) + text() + rnd.choice([b"", b" ", b" \t "]) + eol()
    return out + eol()


def version():
    return b"HTTP/1." + bytes([rnd.choice(b"0129")])


def request():
    path = b"/" + bytes(rnd.choice([rnd.randint(33, 126), rnd.randint(128, 255)]) if rnd.random() < 0.05 else rnd.randint(97, 122) for _ in range(rnd.randint(0, 40)))
    sp = lambda: b" " * rnd.choice([1, 1, 1, 3])
    return (eol() if rnd.random() < 0.1 else b"") + token() + sp() + path + sp() + version() + eol() + headers()


def response():
    msg = rnd.choice([b"", b" ", b" OK", b"  Not Found", b" " + text(), b"x"])
    return version() + b" " * rnd.choice([1, 1, 2]) + b"%03d" % rnd.choice([200, 404, 100, 599, 600, 42]) + msg + eol() + headers()


def chunked():
    out = b""
    for _ in range(rnd.randint(0, 5)):
        size = rnd.choice([1, 2, 5, 15, 16, 17, 100])
        h = "%x" % size
        if rnd.random() < 0.3:
            h = h.upper()
        if rnd.random() < 0.1:
            h = "0" * rnd.randint(1, 17) + h
        ext = rnd.choice([b"", b"", b" ", b";a=b", b" ; c", b"\t;x"])
        out += h.encode() + ext + b"\r\n" + bytes(rnd.getrandbits(8) for _ in range(size)) + b"\r\n"
    out += b"0\r\n"
    if rnd.random() < 0.5:
        for _ in range(rnd.randint(0, 3)):
            out += token() + b": " + token() + eol()
        out += eol()
    if rnd.random() < 0.3:
        out += text()
    if rnd.random() < 0.05:
        out = rnd.choice([b"f" * 16, b"f" * 17, b"7" + b"f" * 15, b"8" + b"0" * 15]) + b"\r\n" + out
    return out


def mutate(b):
    for _ in range(rnd.randint(1, 3)):
        if not b:
            break
        k, i = rnd.randint(0, 4), rnd.randrange(len(b))
        c = bytes([rnd.choice(SPECIAL)])
        b = [b[:i] + b[i + 1:], b[:i] + c + b[i:], b[:i] + c + b[i + 1:], b[:i], b[:i] + b[max(i - 3, 0):]][k]
    return b


for k in range(n):
    for mode, make in (("req", request), ("resp", response), ("hdrs", headers), ("chunk", chunked)):
        d = make()
        if rnd.random() < 0.55:
            d = mutate(d)
        if mode == "chunk":
            rec(mode, d, rnd.choice([0, 0, 1, 2, 7, 64]), 0, rnd.randint(0, 1))
        else:
            rec(mode, d, 0 if rnd.random() < 0.6 else rnd.randint(0, len(d)), rnd.choice(CAPS))
        # now and then every truncation, with and without last_len
        if mode != "chunk" and k % 40 == 0:
            cap = rnd.choice(CAPS)
            for i in range(len(d) + 1):
                rec(mode, d[:i], 0, cap)
                rec(mode, d[:i], rnd.randint(0, i), cap)

# the overhead limit: 100 KB of it, mostly overhead
for ext, step in ((200, 4096), (200, 0), (2, 4096), (20, 1000)):
    body = (b"1;" + b"x" * ext + b"\r\na\r\n") * (130000 // (ext + 7))
    rec("chunk", body, step, 0, 0)

with open(out, "wb") as f:
    f.write(b"".join(recs))
print(len(recs), "records,", own, "from test.c")
