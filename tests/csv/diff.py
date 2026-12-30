#!/usr/bin/env python3
# tests/csv.sh: lib/csv against Python's csv module.
#   diff.py SEED COUNT DIR TOOL
# Four checks, each on COUNT random cases (tests/csv/tool.gx does the G side):
#  1. valid tables: Python's csv.writer writes hostile tables (delimiters,
#     quotes, CR, LF, CRLF, empty and non-ASCII fields; several delimiters,
#     quote characters, quoting modes and terminators); G must read what
#     Python's csv.reader(strict=True) reads.
#  2. damaged tables: those with a few characters inserted or removed. If
#     Python (strict) fails, G must fail; if both succeed, the records agree;
#     if only G fails, it is for a quote in an unquoted field, which Python
#     takes as data.
#  3. the writer: G's bytes for random records equal csv.writer's (minimal
#     quoting), and Python reads them back.
#  4. short reads: some tables through a FIFO written a few bytes at a time,
#     so every read returns a piece of the input.
# Where the two differ by design (SPEC 13) the cases keep out of it: a bare CR
# is data for G and a line end for Python (no case has one outside quotes),
# and blank lines at the end of the input are dropped by both here.
import csv, io, json, os, random, subprocess, sys, threading, time

seed, count, work, tool = int(sys.argv[1]), int(sys.argv[2]), sys.argv[3], sys.argv[4]
rnd = random.Random(seed)

PIECES = ["", "a", "bc", "x y", " ", "  ", ",", ";", "\t", "|", '"', "'", '""', "\n", "\r", "\r\n",
          "é", "日本", " ", "0", "1.5", "a,b", 'say "hi"', "l1\nl2", "end\r\n", "\\", "#"]
DELIMS = [",", ";", "\t", "|"]
QUOTES = ['"', "'"]

def field():
    return "".join(rnd.choice(PIECES) for _ in range(rnd.choice([0, 1, 1, 2, 3, 5])))

def table():
    width = rnd.randint(1, 5)
    rows = []
    for _ in range(rnd.randint(0, 7)):
        w = width if rnd.random() < 0.8 else rnd.randint(0, 6)
        rows.append([field() for _ in range(w)])
    return rows

def dialect():
    d = rnd.choice(DELIMS)
    q = rnd.choice([x for x in QUOTES if x != d])
    return {"delim": d, "quote": q, "crlf": rnd.random() < 0.4}

def write_py(rows, dia, quoting=csv.QUOTE_MINIMAL):
    out = io.StringIO(newline="")
    w = csv.writer(out, delimiter=dia["delim"], quotechar=dia["quote"], quoting=quoting,
                   lineterminator="\r\n" if dia["crlf"] else "\n")
    for r in rows:
        w.writerow(r)
    return out.getvalue()

def read_py(text, dia):
    r = csv.reader(io.StringIO(text, newline=""), delimiter=dia["delim"], quotechar=dia["quote"], strict=True)
    rows = list(r)  # raises csv.Error
    while rows and rows[-1] == []:
        rows.pop()
    return rows

def bare_cr(text):
    i = text.find("\r")
    while i >= 0:
        if text[i + 1:i + 2] != "\n":
            return True
        i = text.find("\r", i + 1)
    return False

jobs, cases = [], []
def read_case(kind, text, dia, expect):
    n = len(cases)
    path = os.path.join(work, "case%d.csv" % n)
    with open(path, "w", encoding="utf-8", newline="") as f:
        f.write(text)
    job = {"op": "read", "file": path, "delim": dia["delim"], "quote": dia["quote"], "lazy": False, "fixed": False}
    jobs.append(job)
    cases.append({"kind": kind, "text": text, "dia": dia, "expect": expect})

def write_case(rows, dia):
    n = len(cases)
    path = os.path.join(work, "case%d.out" % n)
    jobs.append({"op": "write", "out": path, "rows": rows, "delim": dia["delim"], "quote": dia["quote"], "crlf": dia["crlf"]})
    cases.append({"kind": "write", "rows": rows, "dia": dia, "out": path})

def mutate(text, dia):
    for _ in range(100):
        t = text
        for _ in range(rnd.randint(1, 3)):
            i = rnd.randint(0, len(t))
            if rnd.random() < 0.6 or not t:
                t = t[:i] + rnd.choice([dia["quote"], dia["quote"], dia["delim"], "\n", "\r\n", "a"]) + t[i:]
            else:
                t = t[:i] + t[i + 1:]
        if not bare_cr(t):
            return t
    return text

for _ in range(count):
    rows, dia = table(), dialect()
    quoting = rnd.choice([csv.QUOTE_MINIMAL, csv.QUOTE_MINIMAL, csv.QUOTE_ALL])
    text = write_py(rows, dia, quoting)
    read_case("valid", text, dia, read_py(text, dia))
    bad = mutate(text, dia)
    try:
        expect = read_py(bad, dia)
    except csv.Error:
        expect = None
    read_case("damaged", bad, dia, expect)
    write_case(rows, dia)

with open(os.path.join(work, "jobs.jsonl"), "w", encoding="utf-8") as f:
    for j in jobs:
        f.write(json.dumps(j) + "\n")
with open(os.path.join(work, "jobs.jsonl"), "rb") as jf:
    res = subprocess.run([tool], stdin=jf, capture_output=True, timeout=600)
if res.returncode != 0:
    print("FAIL: tool exited %d: %s" % (res.returncode, res.stderr.decode()[-300:]))
    sys.exit(1)
lines = res.stdout.decode("utf-8").split("\n")
if lines and lines[-1] == "":
    lines.pop()

failures = []
cat = {"both fail": 0, "both read": 0, "only G fails (bare quote)": 0}
def fail(case, what):
    failures.append("%s: %s\n   input %r\n   dialect %r" % (case["kind"], what, case.get("text", case.get("rows")), case["dia"]))

pos = 0
for case in cases:
    if case["kind"] == "write":
        if lines[pos] != "ok":
            fail(case, "G said %r" % lines[pos])
        pos += 1
        got = open(case["out"], "rb").read().decode("utf-8")
        want = write_py(case["rows"], case["dia"])
        if got != want:
            fail(case, "bytes: G %r, Python %r" % (got, want))
        else:
            back = read_py(got, case["dia"])
            rows = list(case["rows"])
            while rows and rows[-1] == []:
                rows.pop()
            if back != rows:
                fail(case, "Python reads back %r" % (back,))
        continue
    recs = []
    while lines[pos].startswith("R\t"):
        recs.append(json.loads(lines[pos][2:]))
        pos += 1
    assert lines[pos].startswith("E\t"), lines[pos]
    err = lines[pos][2:]
    pos += 1
    exp = case["expect"]
    if case["kind"] == "valid":
        if err or recs != exp:
            fail(case, "G %r (error %r), Python %r" % (recs, err, exp))
    elif exp is None:
        if not err:
            fail(case, "Python fails, G reads %r" % (recs,))
        cat["both fail"] += 1
    elif err:
        if "bare quote" not in err:
            fail(case, "G fails (%s), Python reads %r" % (err, exp))
        cat["only G fails (bare quote)"] += 1
    else:
        if recs != exp:
            fail(case, "G %r, Python %r" % (recs, exp))
        cat["both read"] += 1

# 4. short reads: a FIFO fed a few bytes at a time
def short_read(text, dia, n):
    path = os.path.join(work, "fifo%d" % n)
    os.mkfifo(path)
    def feed():
        try:
            with open(path, "wb", buffering=0) as w:
                data = text.encode("utf-8")
                i = 0
                while i < len(data):
                    k = rnd_local.choice([1, 1, 2, 3, 7])
                    w.write(data[i:i + k])
                    i += k
                    time.sleep(0.0005)
        except BrokenPipeError:
            pass # the tool stopped reading: its output says why
    t = threading.Thread(target=feed)
    t.start()
    job = {"op": "read", "file": path, "delim": dia["delim"], "quote": dia["quote"], "lazy": False, "fixed": False}
    res = subprocess.run([tool], input=(json.dumps(job) + "\n").encode(), capture_output=True, timeout=60)
    t.join()
    out = res.stdout.decode("utf-8").split("\n")
    recs = [json.loads(l[2:]) for l in out if l.startswith("R\t")]
    err = [l[2:] for l in out if l.startswith("E\t")]
    return recs, err

rnd_local = random.Random(seed + 1)
shorts = 0
for n, case in enumerate(c for c in cases if c["kind"] == "valid"):
    if n >= max(5, min(count // 20, 60)):
        break
    recs, err = short_read(case["text"], case["dia"], n)
    shorts += 1
    if err != [""] or recs != case["expect"]:
        fail(case, "short reads: G %r (error %r), Python %r" % (recs, err, case["expect"]))

if failures:
    print("FAIL: %d of %d cases (seed %d):" % (len(failures), len(cases) + shorts, seed))
    for f in failures[:10]:
        print(" ", f)
    sys.exit(1)
print("check-csv: %d tables, %d damaged tables (%s), %d writes and %d short-read runs agree with Python's csv"
      % (count, count, ", ".join("%d %s" % (v, k) for k, v in cat.items()), count, shorts))
