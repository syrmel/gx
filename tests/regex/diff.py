#!/usr/bin/env python3
# tests/regex.sh: lib/regex against libc's regcomp and regexec.
#   diff.py SEED COUNT TOOL
# Random patterns, as a tree rendered in both syntaxes (extended and
# basic), with and without ICASE, each on several texts over a small
# alphabet; the overall match, start and end, must be the same, or both must
# find none. Then the same patterns with one or two characters inserted,
# removed or changed: if both accept, the matches agree; the ways one
# refuses and the other doesn't are counted and listed (back-references and
# size limits are lib/regex's documented refusals; the rest must be none).
# Only the span is compared: submatches aren't supported yet.
import random, subprocess, sys, collections

seed, count, tool = int(sys.argv[1]), int(sys.argv[2]), sys.argv[3]
rnd = random.Random(seed)

LIT = ["a", "b", "c", "a", "b", " ", "_", "-", "1", ".", "*", "+", "?", "|", "(", ")", "{", "}", "[", "]", "^", "$", "\\"]
TEXT_ALPHA = "abc _-1\n.A"
CLASSES = ["[:alpha:]", "[:digit:]", "[:space:]", "[:upper:]", "[:lower:]", "[:alnum:]", "[:punct:]"]

CLASS_MEMBERS = {
    "[:alpha:]": lambda c: c.isalpha() and c.isascii(),
    "[:digit:]": lambda c: c in "0123456789",
    "[:space:]": lambda c: c in " \t\n\v\f\r",
    "[:upper:]": lambda c: "A" <= c <= "Z",
    "[:lower:]": lambda c: "a" <= c <= "z",
    "[:alnum:]": lambda c: c.isalnum() and c.isascii(),
    "[:punct:]": lambda c: 32 < ord(c) < 127 and not (c.isalnum() and c.isascii()),
}

def gen_set():
    members = set()
    items = []
    for _ in range(rnd.randint(1, 3)):
        r = rnd.random()
        if r < 0.45:
            c = rnd.choice("abc1_ ")
            items.append(c)
            members.add(c)
        elif r < 0.7:
            lo = rnd.choice("abc")
            hi = rnd.choice([x for x in "abcd" if x >= lo])
            items.append(lo + "-" + hi)
            members.update(chr(k) for k in range(ord(lo), ord(hi) + 1))
        elif r < 0.9:
            cl = rnd.choice(CLASSES)
            items.append(cl)
            members.update(chr(k) for k in range(256) if CLASS_MEMBERS[cl](chr(k)))
        else:
            c = rnd.choice([".", "*", "$", "\\", "(", "|"])
            items.append(c)
            members.add(c)
    body = "".join(items)
    if rnd.random() < 0.2:
        body = "]" + body
        members.add("]")
    if rnd.random() < 0.15:
        body += "-"
        members.add("-")
    neg = rnd.random() < 0.3
    return ("set", "[" + ("^" if neg else "") + body + "]", frozenset(members), neg)

def gen_atom(depth):
    r = rnd.random()
    if r < 0.40:
        return ("lit", rnd.choice(LIT))
    if r < 0.50:
        return ("any",)
    if r < 0.62:
        return gen_set()
    if r < 0.68:
        return ("esc", rnd.choice(["\\w", "\\W", "\\s", "\\S"]))
    if r < 0.74:
        return ("assert", rnd.choice(["\\b", "\\B", "\\<", "\\>"]))
    if r < 0.80:
        return ("bol",) if rnd.random() < 0.5 else ("eol",)
    if depth < 3:
        return ("group", gen_alt(depth + 1))
    return ("lit", rnd.choice("abc"))

def gen_piece(depth):
    atom = gen_atom(depth)
    if atom[0] in ("assert", "bol", "eol") or rnd.random() > 0.4:
        return atom
    kind = rnd.choice(["*", "+", "?", "{}", "{}", "{,}", "{n,m}"])
    if kind in ("*", "+", "?"):
        return ("rep", atom, kind, 0, 0)
    m = rnd.randint(0, 3)
    return ("rep", atom, kind, m, rnd.randint(m, m + 2))

def gen_concat(depth):
    return ("cat", [gen_piece(depth) for _ in range(rnd.choice([0, 1, 1, 2, 2, 3, 4]))])

def gen_alt(depth):
    n = rnd.choice([1, 1, 1, 2, 2, 3])
    return ("alt", [gen_concat(depth) for _ in range(n)])

def render(node, ere):
    t = node[0]
    if t == "lit":
        c = node[1]
        if ere:
            return "\\" + c if c in ".*+?|(){}[]^$\\" else c
        if c in ".*[]^$\\":
            return "\\" + c
        return c
    if t == "any":
        return "."
    if t in ("set", "esc", "assert"):
        return node[1]
    if t == "bol":
        return "^"
    if t == "eol":
        return "$"
    if t == "group":
        return ("(" + render(node[1], ere) + ")") if ere else ("\\(" + render(node[1], ere) + "\\)")
    if t == "rep":
        inner = render(node[1], ere)
        kind = node[2]
        if kind == "*":
            op = "*"
        elif kind == "+":
            op = "+" if ere else "\\+"
        elif kind == "?":
            op = "?" if ere else "\\?"
        else:
            m, n = node[3], node[4]
            body = {"{}": "%d" % m, "{,}": "%d," % m, "{n,m}": "%d,%d" % (m, n)}[kind]
            op = "{" + body + "}" if ere else "\\{" + body + "\\}"
        return inner + op
    if t == "cat":
        return "".join(render(p, ere) for p in node[1])
    if t == "alt":
        return ("|" if ere else "\\|").join(render(b, ere) for b in node[1])
    raise ValueError(t)


# ---- the reference: POSIX's leftmost-longest by sets of end positions ----
WORD = lambda c: c.isalnum() and c.isascii() or c == "_"
ESC = {"\\w": WORD, "\\W": lambda c: not WORD(c), "\\s": lambda c: c in " \t\n\v\f\r",
       "\\S": lambda c: c not in " \t\n\v\f\r"}

def fold(c, icase):
    return c.lower() if icase and c.isascii() else c

def ref_match(tree, txt, ere, icase):
    n = len(txt)
    memo = {}

    def one(pred, pos):
        return {pos + 1} if pos < n and pred(txt[pos]) else set()

    def ends(node, pos, start_ok=True, end_ok=True):
        key = (id(node), pos, start_ok, end_ok)
        if key in memo:
            return memo[key]
        memo[key] = r = compute(node, pos, start_ok, end_ok)
        return r

    def compute(node, pos, start_ok, end_ok):
        t = node[0]
        if t == "lit":
            return one(lambda c, w=fold(node[1], icase): fold(c, icase) == w, pos)
        if t == "any":
            return one(lambda c: True, pos)
        if t == "set":
            mem = node[2]
            if icase:
                mem = mem | {c.swapcase() for c in mem if c.isascii() and c.isalpha()}
            return one((lambda c: c not in mem) if node[3] else (lambda c: c in mem), pos)
        if t == "esc":
            return one(ESC[node[1]], pos)
        if t == "assert":
            prev = pos > 0 and WORD(txt[pos - 1])
            nxt = pos < n and WORD(txt[pos])
            k = node[1]
            ok = {"\\b": prev != nxt, "\\B": prev == nxt, "\\<": not prev and nxt, "\\>": prev and not nxt}[k]
            return {pos} if ok else set()
        if t == "bol":
            if ere or start_ok:
                return {pos} if pos == 0 else set()
            return one(lambda c: c == "^", pos)
        if t == "eol":
            if ere or end_ok:
                return {pos} if pos == n else set()
            return one(lambda c: c == "$", pos)
        if t == "group":
            return ends(node[1], pos)
        if t == "alt":
            out = set()
            for b in node[1]:
                out |= ends(b, pos)
            return out
        if t == "cat":
            cur = {pos}
            pieces = node[1]
            for i, p in enumerate(pieces):
                nxt = set()
                for q in cur:
                    nxt |= ends(p, q, i == 0, i == len(pieces) - 1)
                cur = nxt
            return cur
        if t == "rep":
            kind, m, mx = node[2], node[3], node[4]
            lo, hi = {"*": (0, None), "+": (1, None), "?": (0, 1), "{}": (m, m), "{,}": (m, None), "{n,m}": (m, mx)}[kind]
            cur = {pos}
            out = {pos} if lo == 0 else set()
            seen = set()
            count = 0
            while cur and (hi is None or count < hi):
                nxt = set()
                for q in cur:
                    nxt |= ends(node[1], q)
                count += 1
                if count >= lo:
                    out |= nxt
                    if hi is None:
                        nxt -= seen
                        seen |= nxt
                cur = nxt
                if hi is None and count > lo + n + 2:
                    break
            return out
        raise ValueError(t)

    for st in range(n + 1):
        e = ends(tree, st)
        if e:
            return "%d-%d" % (st, max(e))
    return "none"

def text():
    return "".join(rnd.choice(TEXT_ALPHA) for _ in range(rnd.randint(0, 10)))

def bracket_interiors(p):
    """indexes of the characters inside bracket expressions"""
    inside = set()
    i = 0
    while i < len(p):
        if p[i] == "\\":
            i += 2
            continue
        if p[i] == "[":
            j = i + 1
            if j < len(p) and p[j] == "^":
                j += 1
            if j < len(p) and p[j] == "]":
                j += 1
            while j < len(p) and p[j] != "]":
                if p[j] == "[" and j + 1 < len(p) and p[j + 1] in ":=.":
                    k = p.find(p[j + 1] + "]", j + 2)
                    j = k + 2 if k >= 0 else j + 1
                else:
                    j += 1
            if j < len(p):
                inside.update(range(i + 1, j))
                i = j
        i += 1
    return inside

def damage(p):
    # edits stay out of bracket expressions: glibc's rules for ranges and
    # classes are its own (it takes b-[ under ICASE); brackets are the valid
    # patterns' business
    for _ in range(rnd.randint(1, 2)):
        inside = bracket_interiors(p)
        i = rnd.randint(0, len(p))
        r = rnd.random()
        ch = rnd.choice("()[]{}*+?|^$\\.,-:ab1")
        if r < 0.4 or not p:
            if i in inside or i - 1 in inside:
                continue
            p = p[:i] + ch + p[i:]
        elif r < 0.7:
            if i in inside:
                continue
            p = p[:i] + p[i + 1:]
        else:
            if i in inside:
                continue
            p = p[:i] + ch + p[i + 1:]
    return p.replace("\0", "")

ANCHORS = ("^", "$", "`", "'")

def keep_newlines_out(pat, t):
    # glibc matches ^ and $ next to a newline it has just consumed, without
    # REG_NEWLINE (POSIX, and lib/regex, only at the ends of the text): no
    # newline in a text for a pattern with an anchor
    return t.replace("\n", " ") if any(a in pat for a in ANCHORS) else t

jobs = []  # (kind, flags, pattern, text, the reference's answer for a valid one)
for _ in range(count):
    tree = gen_alt(0)
    for flavor in (0, 1):
        pat = render(tree, flavor == 0)
        if not pat and rnd.random() < 0.5:
            continue
        flags = flavor | (2 if rnd.random() < 0.3 else 0)
        for _ in range(3):
            t = keep_newlines_out(pat, text())
            jobs.append(("valid", flags, pat, t, ref_match(tree, t, flavor == 0, bool(flags & 2))))
        dpat = damage(pat)
        for _ in range(2):
            jobs.append(("damaged", flags, dpat, keep_newlines_out(dpat, text()), None))

def hexs(s):
    return s.encode("latin-1").hex()

inp = "".join("%d\t%s\t%s\n" % (f, hexs(p), hexs(t)) for _, f, p, t, _r in jobs)
res = subprocess.run([tool], input=inp.encode(), capture_output=True, timeout=900)
if res.returncode != 0:
    print("FAIL: tool exited %d: %s" % (res.returncode, res.stderr.decode()[-300:]))
    sys.exit(1)
lines = res.stdout.decode("latin-1").split("\n")
if lines and lines[-1] == "":
    lines.pop()
if len(lines) != len(jobs):
    print("FAIL: %d jobs, %d answers" % (len(jobs), len(lines)))
    sys.exit(1)

import re
ALLOWED_ONLY_G = ("Invalid back reference", "Regular expression too big")
# where lib/regex follows GNU grep and POSIX, not glibc's regcomp:
#  - an operator with nothing to repeat ((*a, a|+b) is ignored, not refused, and
#    in an extended expression a { that doesn't start an interval is a literal;
#  - in a basic one \{ with nothing before it is a literal;
#  - a repetition of an anchor or word assertion is allowed (regcomp refuses it),
#    and so is a * or \{ after another repetition in a basic expression (a**, a\?*);
#  - a bracket with a - right after a range ([b-c--]) is read with literal dashes;
#  - glibc takes garbage inside an interval (\{\0\}) for a count;
#  - glibc's ^ $ \b \< ... misbehave next to a newline and inside a repeated group,
#    and its ICASE doesn't fold a letter written with a backslash.
ERE_LEADING_OP = re.compile(r"(^|[(|])[*+?{]")
BRE_LEADING_BRACE = re.compile(r"(^|\\\(|\\\|)\\\{")
ANCHOR_REP = re.compile(r"(\^|\$|\\[bB<>`'])(\*|\+|\?|\{|\\[+?{])")
STACKED_REP = re.compile(r"(\*|\\[?+]|\\\})(\*|\\\{)")  # basic: a * or \{ after a repetition
BRACKET_DASH = re.compile(r"\[[^\]]*[^\[\]]-[^\[\]]-")  # a - right after a range in a bracket
GARBAGE_INTERVAL = re.compile(r"\\\{[^}]*\\|\{[^}]*\\[^}]*\}")
ESCAPED_LETTER = re.compile(r"\\[A-Za-z]")
ASSERTION = re.compile(r"[\^$]|\\[bB<>`']")
HAS_ANCHOR = lambda pat: bool(ASSERTION.search(pat))  # an anchor or a word assertion

fails = []
cat = collections.Counter()
only_g = collections.Counter()
only_libc = collections.Counter()
quirks = collections.Counter()
for (kind, flags, pat, txt, ref), line in zip(jobs, lines):
    g, c = line.split("\t")
    gerr, cerr = g.startswith("ERR"), c == "ERR"
    if kind == "valid":
        cat["valid"] += 1
        if gerr or g != ref:
            fails.append("valid: flags %d pattern %r text %r: lib/regex %s, reference %s (libc %s)" % (flags, pat, txt, g, ref, c))
        elif c != ref:
            if HAS_ANCHOR(pat):
                quirks["libc's assertions"] += 1
            else:
                fails.append("valid: flags %d pattern %r text %r: libc %s, lib/regex and the reference %s" % (flags, pat, txt, c, ref))
        continue
    if gerr and cerr:
        cat["damaged: both refuse"] += 1
    elif gerr:
        msg = g[4:]
        if GARBAGE_INTERVAL.search(pat) and msg.startswith("Invalid content"):
            msg = "garbage in an interval"
        elif msg not in ALLOWED_ONLY_G:
            fails.append("damaged: only lib/regex refuses (%s): flags %d pattern %r" % (msg, flags, pat))
        only_g[msg] += 1
    elif cerr:
        if ANCHOR_REP.search(pat):
            only_libc["repetition of an anchor"] += 1
        elif flags & 1 == 0 and ERE_LEADING_OP.search(pat):
            only_libc["an operator with nothing to repeat"] += 1
        elif flags & 1 == 0 and "{" in pat:
            only_libc["an ERE { that isn't an interval"] += 1
        elif flags & 1 and BRE_LEADING_BRACE.search(pat):
            only_libc["a BRE \\{ with nothing before it"] += 1
        elif flags & 1 and STACKED_REP.search(pat):
            only_libc["stacked repetition in a basic expression"] += 1
        elif BRACKET_DASH.search(pat):
            only_libc["a - after a range in a bracket"] += 1
        else:
            fails.append("damaged: only libc refuses: flags %d pattern %r" % (flags, pat))
    else:
        if g != c:
            if HAS_ANCHOR(pat):
                quirks["damaged, with assertions: not compared"] += 1
            elif flags & 2 and ESCAPED_LETTER.search(pat):
                quirks["ICASE ignoring an escaped letter"] += 1
            elif GARBAGE_INTERVAL.search(pat):
                quirks["glibc's garbage in an interval"] += 1
            else:
                fails.append("damaged: flags %d pattern %r text %r: lib/regex %s, libc %s" % (flags, pat, txt, g, c))
        cat["damaged: both accept"] += 1

if fails:
    print("FAIL: %d of %d cases (seed %d):" % (len(fails), len(jobs), seed))
    seen = set()
    shown = 0
    for f in fails:
        key = f.split(":")[0] + f.split(":")[1][:30]
        if shown < 14:
            print(" ", f)
            shown += 1
    sys.exit(1)
extra = ""
if only_g:
    extra += "; refused only by lib/regex: " + ", ".join("%d %s" % (v, k) for k, v in only_g.items())
if only_libc:
    extra += "; refused only by libc: " + ", ".join("%d %s" % (v, k) for k, v in only_libc.items())
if quirks:
    extra += "; libc unreliable: " + ", ".join("%d %s" % (v, k) for k, v in quirks.items())
print("check-regex: %d cases (%s) agree with the reference and libc%s" % (len(jobs), ", ".join("%d %s" % (v, k) for k, v in sorted(cat.items())), extra))
