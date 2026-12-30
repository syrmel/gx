# targen.py SEED N DIR: N cases for tests/corpus/microtar.sh, each a directory
# DIR/NNNNN with a script of operations (ref/microtar_dump.c, microtar/dump.gx)
# and the archives it starts from. A third of the cases write archives and read
# them back, a third read generated archives, a third read damaged ones: bytes
# changed, spans overwritten, removed or doubled, the file cut, the checksum
# usually made right again so that parsing goes on past it.
import os
import random
import sys

BLOCK = 512
SMALL = [0, 1, 2, 7, 8, 64, 100, 511, 512, 513, 1000, 1024, 1025]
WORDS = ["a", "bb", "file", "dir/", "x.txt", "é", " ", ".", "..", "long-name-", "7", "0"]


def name(r, top=99):
    if r.random() < 0.1:
        n = r.randint(0, top)
        s = "".join(r.choice("abcxyz019/._- ") for _ in range(n))
    else:
        s = "".join(r.choice(WORDS) for _ in range(r.randint(0, 5)))
    return s.encode()[:top].decode(errors="ignore")


def number(r):
    k = r.random()
    if k < 0.5:
        return r.randint(0, 5000)
    if k < 0.8:
        return r.choice([0, 1, 7, 8, 0o644, 0o7777777, 0o10000000, 2**31 - 1, 2**31, 2**32 - 512, 2**32 - 1])
    return r.randrange(2**32)


def checksum(h):
    return 256 + sum(h[:148]) + sum(h[156:BLOCK])


def seal(h):
    c = ("%06o" % checksum(h)).encode() + b"\0 "
    h[148:156] = c[:8]


def field(r, v, width):
    """a number as tar programs write one, and as they don't"""
    k = r.random()
    if k < 0.7:
        s = ("%0*o" % (width - 1, v))[-(width - 1):].encode() + b"\0"
    elif k < 0.8:
        s = ("%*o " % (width - 2, v)).encode()
    elif k < 0.85:
        s = ("%o" % v).encode() + b"\0"
    elif k < 0.9:
        s = r.choice([b"-", b"+", b"  -", b"\t"]) + ("%o" % (v % 4096)).encode() + b"\0"
    elif k < 0.95:
        s = r.choice([b"", b" ", b"x", b"-", b"9", b"0x1f"]) + b"\0"
    else:
        s = bytes([0x80]) + v.to_bytes(width - 1, "big")
    return s[:width].ljust(width, b"\0")


def header(r, nm, size, kind):
    h = bytearray(BLOCK)
    h[0:100] = nm.encode()[:99].ljust(100, b"\0")
    h[100:108] = field(r, r.choice([0o644, 0o755, 0]), 8)
    h[108:116] = field(r, r.randint(0, 70000), 8)
    h[116:124] = field(r, r.randint(0, 70000), 8)
    h[124:136] = field(r, size, 12)
    h[136:148] = field(r, number(r), 12)
    h[156] = kind
    if kind in (ord("1"), ord("2")):
        h[157:257] = name(r).encode().ljust(100, b"\0")
    if r.random() < 0.5:
        h[257:265] = b"ustar\x0000"
    seal(h)
    return h


def archive(r):
    """an archive and the names and sizes in it"""
    out = bytearray()
    entries = []
    for _ in range(r.choice([0, 1, 1, 2, 3, 5, 12])):
        nm = name(r)
        kind = r.choice([ord("0")] * 6 + [ord("5"), ord("2"), 0, 200])
        size = 0 if kind == ord("5") else r.choice(SMALL + [r.randint(0, 3000)])
        out += header(r, nm, size, kind)
        out += bytes(r.randrange(256) for _ in range(size))
        out += bytes(-size % BLOCK)
        entries.append((nm, size))
    if r.random() < 0.8:
        out += bytes(BLOCK * r.choice([1, 2, 2]))
    return out, entries


def span(r, n):
    i = r.randrange(n)
    return i, min(n, i + r.choice([1, 1, 2, 4, 8, 16, 64, 128, 256, 512]))


def damage(r, a):
    for _ in range(r.choice([1, 1, 2, 3, 5])):
        if not a:
            a += bytes(r.randrange(256) for _ in range(r.randint(1, 1500)))
            continue
        # mostly in a header
        heads = len(a) // BLOCK
        base = r.randrange(heads) * BLOCK if heads and r.random() < 0.85 else 0
        k = r.randrange(7)
        i, j = span(r, min(BLOCK, len(a) - base))
        i, j = base + i, base + j
        if k == 0:
            a[i] ^= 1 << r.randrange(8)
        elif k == 1:
            a[i:j] = bytes(r.randrange(256) for _ in range(j - i))
        elif k == 2:
            a[i:j] = bytes([r.choice(b"\0 7019a-+\xff")]) * (j - i)
        elif k == 3:
            a[i:j] = bytes(r.choice(b"01234567") for _ in range(j - i))
        elif k == 4:
            del a[i:j]
        elif k == 5:
            a[i:i] = a[i:j]
        else:
            del a[r.randrange(len(a)):]
        if base + BLOCK <= len(a) and r.random() < 0.8:
            h = a[base:base + BLOCK]
            seal(h)
            a[base:base + BLOCK] = h
    return a


def reading(r, path, entries, ops):
    ops.append(["open", path, r.choice(["r", "r", "r", "rb"])])
    names = [n for n, _ in entries] or [name(r)]
    sizes = [s for _, s in entries] or [0]
    for _ in range(r.randint(1, 30)):
        k = r.randrange(20)
        if k < 5:
            ops.append(["header"])
        elif k < 9:
            ops.append(["next"])
        elif k < 12:
            ops.append(["find", r.choice(names) if r.random() < 0.8 else name(r)])
        elif k < 16:
            ops.append(["read", r.choice(sizes + SMALL + [r.randint(0, 600)])])
        elif k == 16:
            ops.append(["rewind"])
        elif k == 17:
            ops.append(["seek", r.choice([0, BLOCK, 2 * BLOCK, BLOCK * r.randint(0, 20), r.randint(0, 5000), number(r)])])
        elif k == 18 and r.random() < 0.3:
            ops.append(r.choice([["wfile", name(r), r.choice(SMALL)], ["wdata", "6162"], ["finalize"]]))
        elif k == 19 and r.random() < 0.3:
            ops.append(r.choice([["close"], ["open", path, "r"], ["open", "none.tar", "r"], ["open", path, "x"]]))
    ops.append(["close"])


def writing(r, path, mode, ops, entries):
    ops.append(["open", path, mode])
    for _ in range(r.randint(0, 8)):
        nm = name(r)
        size = r.choice(SMALL + [r.randint(0, 3000)])
        k = r.randrange(10)
        if k < 5:
            ops.append(["wfile", nm, size])
        elif k == 5:
            ops.append(["wdir", nm])
            continue
        elif k < 8:
            size = size if r.random() < 0.7 else number(r)
            ops.append(["wheader", number(r), number(r), size, number(r),
                        r.choice([0, 48, 53, 50, 200, 256, number(r)]), nm, name(r)])
        elif k == 8:
            # an operation out of place
            ops.append(r.choice([["header"], ["next"], ["find", nm], ["read", 5], ["rewind"],
                                 ["seek", r.randint(0, 3000)], ["wdata", "00ff"]]))
            continue
        else:
            ops.append(["finalize"])
            continue
        entries.append((nm, size if size < 5000 else 0))
        left = size if size < 5000 else r.randint(0, 100)
        if r.random() < 0.1:
            left += r.randint(-5, 5)
        while left > 0:
            n = left if r.random() < 0.6 else r.randint(1, left)
            ops.append(["wdata", bytes(r.randrange(256) for _ in range(n)).hex()])
            left -= n
    if r.random() < 0.85:
        ops.append(["finalize"])
    ops.append(["close"])


def case(r, kind, d):
    ops = []
    os.mkdir(d)
    if kind == 0:
        entries = []
        writing(r, "out.tar", r.choice(["w", "w", "wb"]), ops, entries)
        if r.random() < 0.3:
            writing(r, "out.tar", "a", ops, entries)
        reading(r, "out.tar", entries, ops)
    else:
        a, entries = archive(r)
        if kind == 2:
            a = damage(r, a)
        with open(os.path.join(d, "in.tar"), "wb") as f:
            f.write(a)
        reading(r, "in.tar", entries, ops)
    with open(os.path.join(d, "script"), "wb") as f:
        for op in ops:
            f.write("\t".join(str(x) for x in op).encode() + b"\n")


def main():
    seed, n, top = int(sys.argv[1]), int(sys.argv[2]), sys.argv[3]
    for i in range(n):
        case(random.Random(seed * 1000003 + i), i % 3, os.path.join(top, "%05d" % i))


main()
