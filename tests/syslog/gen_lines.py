# usage: python3 -I gen_lines.py SEED N: N lines (no newline inside one) of
# syslog-like bytes, for tests/syslog/refcheck.sh: the lines of
# examples/gsyslog/sample.log and tests/syslog/malformed.txt, each mutated a
# few ways (a byte changed to any byte, cut short, bytes inserted or deleted,
# two lines spliced, the priority or a field's separator broken). Deterministic.
import os, random, sys

seed, n = int(sys.argv[1]), int(sys.argv[2])
rnd = random.Random(seed)
here = os.path.dirname(os.path.abspath(__file__))

def unesc(s):
    out, i = bytearray(), 0
    while i < len(s):
        if s[i] == 0x5C and i + 1 < len(s):
            c = chr(s[i + 1])
            if c in "nrte0\\":
                out.append({"n": 11, "r": 13, "t": 9, "e": 27, "0": 0, "\\": 92}[c])
                i += 2
                continue
            if c == "x" and i + 3 < len(s):
                try:
                    out.append(int(s[i + 2 : i + 4], 16))
                    i += 4
                    continue
                except ValueError:
                    pass
        out.append(s[i])
        i += 1
    return bytes(out)

seeds = []
for path in (os.path.join(here, "../../examples/gsyslog/sample.log"), os.path.join(here, "malformed.txt")):
    for line in open(path, "rb").read().split(b"\n"):
        if line:
            seeds.append(unesc(line))
seeds += [b"<13>1 2026-11-30T23:10:00Z h a 1 m - x", b"<34>Oct 11 22:14:15 h su[1]: m", b"<190>1 - - - - - -", b"<0>", b"",
          # no host (glibc syslog(3), logger), and IPv6 hosts, which have colons inside
          b"<13>Nov  5 23:10:00 sshd[12]: hello", b"<13>Nov  5 23:10:00 sudo: pam_unix(sudo:session): opened", b"<13>Nov  5 23:10:00 fe80:: app: m", b"<13>Nov  5 23:10:00 ::1 app[1]: m", b"<13>Nov  5 23:10:00 :"]

def mutate(b):
    b = bytearray(b)
    for _ in range(rnd.choice((0, 1, 1, 2, 3))):
        k = rnd.randrange(8)
        if k == 0 and b:
            b[rnd.randrange(len(b))] = rnd.randrange(256)
        elif k == 1 and b:
            del b[rnd.randrange(len(b)) :]
        elif k == 2:
            b.insert(rnd.randrange(len(b) + 1), rnd.randrange(256))
        elif k == 3 and b:
            del b[rnd.randrange(len(b))]
        elif k == 4:
            b += rnd.choice(seeds)[: rnd.randrange(40)]
        elif k == 5 and b:
            i = rnd.randrange(len(b))
            b[i : i + 1] = rnd.choice((b" ", b"  ", b"[", b"]", b"\\", b"\"", b"<", b">", b":", b"-"))
        elif k == 6 and b:
            b[0:0] = rnd.choice((b"<", b"<1", b"<19", b"<191>", b"<192>", b"<1>1 ", b"<13>Nov  5 23:10:00 "))
        elif k == 7:
            b *= rnd.randrange(1, 4)
    return bytes(b).replace(b"\n", b"\x0b")[:8000]

out = sys.stdout.buffer
for _ in range(n):
    out.write(mutate(rnd.choice(seeds)) + b"\n")
