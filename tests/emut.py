#!/usr/bin/env python3
"""usage: tests/emut.py [-u] [-j N] [-v]    (make check-emut)

Mutation testing of the C gxc writes. Every check the generated C makes at
run time is a site:

    if (COND)
        gxr_panic(line, "message");

A mutant drops one check (COND becomes 0 && (COND)) in the C of the programs
that contain it, and tests/run's programs must notice: the same stdout and
exit status as without the mutation, or the mutant is killed. A mutant no
program kills is a check no test reaches: a test is missing.

A check is its condition and message: the generated C repeats it for every
type (gxr_at_sRow, gxr_at_sPoint, ...), and a mutant drops all of them at
once, so it asks whether any test exercises that kind of check at all. For
each, the programs are tried panic tests naming the message first, then
the other panic tests, then the rest, until one is killed.
tests/emut.expected lists survivors reviewed as right, each with its reason;
a new survivor, or one gone, fails (-u writes tests/emut.expected.new).
Needs cc and python3; tcc too if there is one (a mutant is built with each).
"""
import glob
import hashlib
import multiprocessing
import os
import re
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
os.chdir(ROOT)
GXC = os.environ.get("GXC", "./gxc")
SITE = re.compile(r'^(?P<ind>[ \t]*)if \((?P<cond>.+)\)\n(?P=ind)\t(?P<call>gxr_panic\((?:line|0), "(?P<msg>(?:[^"\\]|\\.)*)"\);)', re.M)
HEADER = re.compile(r'^[A-Za-z_][^\n;{}]*\)\s*$', re.M)
LIMIT = int(os.environ.get("EMUT_LIMIT", "20"))
# the C compilers a mutant is built with: it is killed if a test fails under
# any (tcc takes the macro forms of the overflow checks, cc the builtins)
CCS = [["cc", "-O0"]] + ([["tcc"]] if subprocess.run(["which", "tcc"], capture_output=True).returncode == 0 else [])


def run(cmd, stdin=None, timeout=LIMIT):
    try:
        p = subprocess.run(cmd, stdin=stdin, capture_output=True, timeout=timeout)
        return p.returncode, p.stdout, p.stderr
    except subprocess.TimeoutExpired:
        return 124, b"", b"timeout"


def programs():
    out = []
    for src in sorted(glob.glob("tests/run/*.gx")):
        text = open(src, encoding="utf-8", errors="replace").read()
        if "// e2e: a network namespace of its own" in text:
            continue
        out.append(src)
    return out


def golden(src):
    base = src[:-3]
    panic = src.endswith("_panic.gx")
    args = open(base + ".args").read().split() if os.path.exists(base + ".args") else []
    inp = base + ".in" if os.path.exists(base + ".in") else os.devnull
    if panic:
        want = open(base + ".err", "rb").read() if os.path.exists(base + ".err") else b""
    else:
        want = open(base + ".out", "rb").read() if os.path.exists(base + ".out") else b""
    return panic, args, inp, want


def outcome_ok(src, rc, out, err):
    panic, _, _, want = golden(src)
    if panic:
        return rc == 2 and err.strip() == want.strip()
    return rc == 0 and out.strip() == want.strip()


def sites_of(text):
    """(key, mutated text builder) for every check site of a C file."""
    res = []
    for m in SITE.finditer(text):
        res.append(((m.group("cond"), m.group("msg")), m))
    return res


def mutate(text, key):
    """text with every site of the check key dropped."""
    out, last = [], 0
    for k, m in sites_of(text):
        if k != key:
            continue
        a, b = m.span()
        out.append(text[last:a])
        out.append(text[a:b].replace("if (" + k[0] + ")", "if (0 && (" + k[0] + "))", 1))
        last = b
    out.append(text[last:])
    return "".join(out)


def libs_of(text):
    mm = re.match(r"/\* gx-link:(.*) \*/", text)
    return mm.group(1).split() if mm else []


def prepare(src, tmp):
    """The C of src (None if gxc refuses it) and its sites."""
    rc, out, err = run([GXC, src])
    if rc != 0:
        return None
    return out.decode("utf-8", "replace")


def try_program(args):
    key, src, ctext, tmp = args
    mt = mutate(ctext, key)
    h = hashlib.md5((src + repr(key)).encode()).hexdigest()[:12]
    cfile = os.path.join(tmp, h + ".c")
    exe = os.path.join(tmp, h)
    open(cfile, "w").write(mt)
    res = "build"  # a mutant that doesn't build is not a test's business
    for cc in CCS:
        if cc[0] == "tcc" and "#define GXR_THREADS 1" in ctext:
            continue  # tcc has no threads
        rc, _, _ = run(cc + ["-std=c11", "-w", "-o", exe, cfile] + libs_of(ctext) + ["-lm", "-lpthread"])
        if rc != 0:
            continue
        panic, a, inp, _ = golden(src)
        with open(inp, "rb") as f:
            rc, out, err = run([exe] + a, stdin=f)
        if not outcome_ok(src, rc, out, err):
            res = "killed"
            break
        res = "survived"
    for p in (cfile, exe):
        try:
            os.unlink(p)
        except OSError:
            pass
    return res


def mutant_job(job):
    key, progs, texts, tmp, goldmsgs = job
    # panic tests naming the message first, then other panic tests, then the rest
    msg = key[1].replace('\\"', '"')
    first = [p for p in progs if p.endswith("_panic.gx") and msg.encode() in goldmsgs.get(p, b"")]
    second = [p for p in progs if p.endswith("_panic.gx") and p not in first]
    rest = [p for p in progs if not p.endswith("_panic.gx")]
    tried = 0
    for p in first + second + rest:
        r = try_program((key, p, texts[p], tmp))
        if r == "killed":
            return key, "killed", p, tried
        if r in ("survived", "build"):
            tried += 1
    return key, "survived", "", tried


def main():
    args = sys.argv[1:]
    update = "-u" in args
    jobs = int(args[args.index("-j") + 1]) if "-j" in args else os.cpu_count() or 4
    verbose = "-v" in args
    progs = programs()
    texts = {}
    for p in progs:
        t = prepare(p, None)
        if t is not None:
            texts[p] = t
    sites = {}  # key -> programs containing it
    for p, t in texts.items():
        for key, _ in sites_of(t):
            sites.setdefault(key, [])
            if p not in sites[key]:
                sites[key].append(p)
    goldmsgs = {p: golden(p)[3] for p in texts if p.endswith("_panic.gx")}
    tmp = tempfile.mkdtemp(prefix="emut")
    joblist = [(k, v, {p: texts[p] for p in v}, tmp, goldmsgs) for k, v in sorted(sites.items())]
    print(f"emut: {len(texts)} programs, {len(joblist)} checks", flush=True)
    with multiprocessing.Pool(jobs) as pool:
        results = pool.map(mutant_job, joblist, chunksize=1)
    survivors = sorted(f"\"{k[1]}\" | if ({k[0]})" for k, st, _, _ in results if st == "survived")
    if verbose:
        for k, st, p, n in results:
            print(st, p, k[1])
    killed = len(results) - len(survivors)
    print(f"emut: {killed} of {len(results)} checks killed, {len(survivors)} survive")
    if update:
        open("tests/emut.expected.new", "w").write("\n".join(survivors) + "\n")
        print("emut: wrote tests/emut.expected.new")
        return 0
    want = []
    if os.path.exists("tests/emut.expected"):
        want = sorted(l.rstrip("\n") for l in open("tests/emut.expected") if l.strip() and not l.startswith("#"))
    new = [s for s in survivors if s not in want]
    gone = [s for s in want if s not in survivors]
    for s in new:
        print("emut: SURVIVES (no test notices it gone):", s)
    for s in gone:
        print("emut: reviewed survivor now killed (remove it from tests/emut.expected):", s)
    return 1 if new or gone else 0


if __name__ == "__main__":
    sys.exit(main())
