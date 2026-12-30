#!/usr/bin/env python3
"""errcat: keep docs/ERRORS.md in step with the messages in src/*.c.

usage: tools/errcat.py [--check] [--doc FILE]

Finds every error, warning and note gxc can print (cerr, ecerr, cwarn, cnote,
error_at, and the die() calls that say "error:"), pairs each with a golden
example from tests/*/*.err, and merges the result into the doc:

  - an entry is keyed by its message template; it keeps its code and whatever
    was written in "Why" and "Fix" (hand-written text is never overwritten);
  - a new template gets the next free code of its range;
  - a template no longer in the source stays, marked (gone), so its code is
    never reused;
  - source line, example and "names" are refreshed every run.

--check writes nothing and exits 1 if the doc is out of date (for make test).
Codes are provisional until the compiler prints them.
"""
import glob
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

# call name -> (kind, index of the format argument)
CALLS = {
    "cerr": ("error", 3),
    "ecerr": ("error", 4),
    "cwarn": ("warning", 2),
    "cnote": ("note", 1),  # notes have no code
    "cwarn_unneeded": ("warning", 2),
    "lex_die": ("error", 4),
    "error_at": ("error", 4),
}
# first code of each range, by the file the message is in
RANGE = {
    "lex.c": ("E", 0),
    "parse.c": ("E", 0),
    "check.c": ("E", 1000),
    "types.c": ("E", 1000),
    "escape.c": ("E", 2000),
    "esc_call.c": ("E", 2000),
    "esc_sum.c": ("E", 2000),
    "esc_grow.c": ("E", 2000),
    "esc_excl.c": ("E", 2000),
    "esc_wait.c": ("E", 2000),
    "borrow.c": ("E", 2000),
    "cbound.c": ("E", 2000),
    "main.c": ("E", 3000),
    "emit.c": ("E", 3000),
    "index.c": ("E", 3000),
}
WRANGE = 1000  # warnings: W1000 up


def unescape(s):
    return re.sub(r'\\(["\\ntr])', lambda m: {"n": "\n", "t": "\t", "r": "\r"}.get(m.group(1), m.group(1)), s)


def skip_string(src, i):
    q = src[i]
    i += 1
    while src[i] != q:
        i += 2 if src[i] == "\\" else 1
    return i + 1


def strip_comments(src):
    out = []
    i = 0
    while i < len(src):
        if src.startswith("/*", i):
            j = src.index("*/", i) + 2
            out.append(re.sub(r"[^\n]", " ", src[i:j]))
            i = j
        elif src.startswith("//", i):
            j = src.find("\n", i)
            j = len(src) if j < 0 else j
            out.append(" " * (j - i))
            i = j
        elif src[i] in "\"'":
            j = skip_string(src, i)
            out.append(src[i:j])
            i = j
        else:
            out.append(src[i])
            i += 1
    return "".join(out)


def split_args(src, i):
    """src[i] is just after '('; returns (args, index after ')')."""
    args, depth, start = [], 0, i
    while True:
        c = src[i]
        if c in "\"'":
            i = skip_string(src, i)
            continue
        if c in "([{":
            depth += 1
        elif c in ")]}":
            if depth == 0:
                args.append(src[start:i])
                return args, i + 1
            depth -= 1
        elif c == "," and depth == 0:
            args.append(src[start:i])
            start = i + 1
        i += 1


def templates(arg):
    """The message templates in a format argument: each run of adjacent
    string literals (a ternary gives two or more)."""
    out, cur, i = [], None, 0
    while i < len(arg):
        c = arg[i]
        if c == '"':
            j = skip_string(arg, i)
            cur = (cur or "") + unescape(arg[i + 1 : j - 1])
            i = j
        elif c.isspace():
            i += 1
        else:
            if cur is not None:
                out.append(cur)
                cur = None
            i += 1
    if cur is not None:
        out.append(cur)
    return out


CODE = re.compile(r"\b[EW]\d{4}\b")


def collect():
    """Every message in the source: (kind, template, file, line, code), the
    code being the one the call site names (None for a note)."""
    found = []
    dynamic = []
    for path in sorted(glob.glob(os.path.join(ROOT, "src", "*.c"))):
        name = os.path.basename(path)
        src = strip_comments(open(path, encoding="utf-8", errors="replace").read())
        for m in re.finditer(r"\b(cerr|ecerr|cwarn_unneeded|cwarn|cnote|error_at|lex_die|die|fprintf)\s*\(", src):
            fn = m.group(1)
            line = src.count("\n", 0, m.start()) + 1
            # a definition or a prototype, not a call
            before = src[max(0, src.rfind("\n", 0, m.start())) : m.start()]
            if re.search(r"\b(void|int|static|_Noreturn)\b", before):
                continue
            args, _ = split_args(src, m.end())
            if fn in ("die", "fprintf"):  # "...: error: text [" E0017 "]"
                if fn == "fprintf":
                    if len(args) < 2 or args[0].strip() != "stderr":
                        continue
                    args = args[1:]
                if not args:
                    continue
                for t in templates(CODE.sub(lambda mo: '"' + mo.group(0) + '"', args[0])):
                    mm = re.search(r"(?:^|: )(error|warning): (.*?)(?: \[([EW]\d{4})\])?\n?$", t, re.S)
                    if mm and t.startswith("%s:") and mm.group(2) not in ("%s", "%s [%s]"):
                        if mm.group(3):
                            found.append((mm.group(1), mm.group(2), name, line, mm.group(3)))
                        else:
                            dynamic.append((fn, name, line, "no code: " + mm.group(2)))
                continue
            kind, idx = CALLS[fn]
            if len(args) <= idx:
                continue
            ts = [t for t in templates(args[idx]) if t.strip() != "%s"]  # "%s": a wrapper
            if not ts:
                dynamic.append((fn, name, line, " ".join(args[idx].split())))
            codes = CODE.findall(args[idx - 1]) if kind != "note" else []
            if kind != "note" and len(codes) != len(ts):
                dynamic.append((fn, name, line, "codes %s for %d messages" % (codes, len(ts))))
                continue
            for i, t in enumerate(ts):
                found.append((kind, t, name, line, codes[i] if codes else None))
    return found, dynamic


def placeholders(t):
    return re.findall(r"%(?:[-+ #0]*\d*(?:\.\d+)?)(?:hh|h|ll|l|z|j|t)?[sdiucxXp]", t.replace("%%", ""))


def pattern(t):
    parts = re.split(r"(%(?:[-+ #0]*\d*(?:\.\d+)?)(?:hh|h|ll|l|z|j|t)?[sdiucxXp]|%%)", t)
    rx = ""
    for p in parts:
        if p == "%%":
            rx += "%"
        elif p.startswith("%") and len(p) > 1:
            rx += ".*?"
        else:
            rx += re.escape(p)
    return re.compile("^" + rx, re.S)  # a prefix: cerr may append a sentence


def goldens():
    """(kind, message, test file) for every diagnostic line in tests/*/*.err."""
    out = []
    for path in sorted(glob.glob(os.path.join(ROOT, "tests", "*", "*.err"))):
        base = os.path.relpath(path, ROOT)[:-4] + ".gx"
        for line in open(path, encoding="utf-8", errors="replace"):
            m = re.match(r"^\S+?:\d+:\d+: (error|warning|note): (.*)$", line.rstrip("\n"))
            if m:
                out.append((m.group(1), re.sub(r" \[[EW]\d{4}\]$", "", m.group(2)), base))
    return out


# ---- the doc -------------------------------------------------------------

HEAD = """# G: errors and warnings

Every error and warning gxc can print, one entry each. gxc prints the code at
the end of the line (`error: text [E1042]`), and `gx explain CODE` shows the
entry. Ranges by the part of the compiler: E0xxx lexer and parser, E1xxx
checker, E2xxx escape rules and borrows, E3xxx driver and imports, Wxxxx
warnings. A code marked (gone) is no longer printed and is not reused.

**Names** says what the message points at, counted from its `%` fields. Not
every entry has a **Why** and a **Fix** yet. Notes (the lines printed after an
error) have no code; they are listed at the end.

This file is generated by `tools/errcat.py`, which keeps the hand-written
**Why** and **Fix** lines and refreshes the rest.

"""

ENTRY = re.compile(r"^### ([EW]\d{4}) (?:\(gone\) )?(.*)$")


def read_doc(path):
    """code -> dict(code, msg, why, fix)."""
    ents = {}
    if not os.path.exists(path):
        return ents
    cur = None
    for line in open(path, encoding="utf-8"):
        line = line.rstrip("\n")
        m = ENTRY.match(line)
        if m:
            cur = {"code": m.group(1), "msg": m.group(2).strip("`"), "why": "", "fix": ""}
            ents[cur["code"]] = cur
            continue
        if cur is None:
            continue
        for key, tag in (("why", "**Why:**"), ("fix", "**Fix:**")):
            if line.startswith(tag):
                cur[key] = line[len(tag) :].strip()
    return ents


def next_code(prefix_range, used):
    """The first free code of a range: e0 e1 e2 e3 w."""
    pre, base = ("W", WRANGE) if prefix_range == "w" else ("E", int(prefix_range[1]) * 1000)
    n = base + 1
    while f"{pre}{n:04d}" in used:
        n += 1
    return f"{pre}{n:04d}"


def names_text(t):
    ph = placeholders(t)
    return "nothing" if not ph else f"{len(ph)} field" + ("s" if len(ph) > 1 else "") + " (" + " ".join(ph) + ")"


def render(path):
    found, dynamic = collect()
    gold = goldens()
    old = read_doc(path)
    entries = {}
    for kind, t, file, line, code in found:
        if kind == "note" or code in entries:
            continue
        e = old.get(code) or {"code": code, "why": "", "fix": ""}
        e.update(msg=t, kind=kind, file=file, line=line, gone=False)
        entries[code] = e
    for code, e in old.items():
        if code not in entries:
            e.update(kind="warning" if code[0] == "W" else "error", gone=True, file="", line=0)
            entries[code] = e
    for e in entries.values():
        if not e["gone"]:
            rx = pattern(e["msg"])
            e["example"] = next(((m, f) for k, m, f in gold if k == e["kind"] and rx.match(m)), None)
    out = [HEAD]
    kinds = {"error": 0, "warning": 0}
    for e in sorted(entries.values(), key=lambda e: e["code"]):
        kinds[e["kind"]] += 1
        out.append(f"### {e['code']} " + ("(gone) " if e["gone"] else "") + f"`{e['msg']}`\n")
        if not e["gone"]:
            out.append(f"`src/{e['file']}:{e['line']}` · names: {names_text(e['msg'])}\n")
            ex = e.get("example")
            out.append("Example: " + (f"`{ex[1]}`: {ex[0]}" if ex else "none in the goldens (a test is missing)") + "\n")
        if e["why"]:
            out.append(f"**Why:** {e['why']}\n")
        if e["fix"]:
            out.append(f"**Fix:** {e['fix']}\n")
    notes = sorted({t for k, t, _, _, _ in found if k == "note"})
    out.append("## Notes\n")
    out.append("Printed after an error to say where to look.\n")
    for t in notes:
        out.append(f"- `{t}`")
    out.append("")
    if dynamic:
        out.append("## Built at run time\n")
        out.append("Messages whose text gxc builds in a variable; they need a look by hand.\n")
        for fn, file, line, arg in dynamic:
            out.append(f"- `src/{file}:{line}` {fn}: `{arg}`")
        out.append("")
    header = ["/* Generated by tools/errcat.py from docs/ERRORS.md: do not edit.",
              " * One macro per code, the string a call site names: cerr(c, n, E1042, \"...\"). */"]
    header += [f'#define {c} "{c}"' for c in sorted(entries)]
    return "\n".join(out), kinds, dynamic, "\n".join(header) + "\n"


def main():
    args = sys.argv[1:]
    check = "--check" in args
    path = os.path.join(ROOT, "docs", "ERRORS.md")
    hpath = os.path.join(ROOT, "src", "diag.h")
    if "--doc" in args:
        path = args[args.index("--doc") + 1]
        hpath = os.devnull
    if "--next" in args:  # reserve the next free code of a range: e0 e1 e2 e3 w
        old = read_doc(path)
        code = next_code(args[args.index("--next") + 1], set(old))
        old[code] = {"code": code, "msg": "(reserved)", "why": "", "fix": ""}
        text = open(path, encoding="utf-8").read()
        text = text.replace("## Notes\n", f"### {code} `(reserved)`\n\n**Why:** \n\n**Fix:** \n\n## Notes\n", 1)
        open(path, "w", encoding="utf-8").write(text)
        text, kinds, dynamic, header = render(path)
        open(path, "w", encoding="utf-8").write(text)
        open(hpath, "w", encoding="utf-8").write(header)
        print(code)
        return 0
    text, kinds, dynamic, header = render(path)
    if check:
        cur = open(path, encoding="utf-8").read() if os.path.exists(path) else ""
        hcur = open(hpath, encoding="utf-8").read() if os.path.exists(hpath) else ""
        if cur != text or (hpath != os.devnull and hcur != header):
            print("errcat: docs/ERRORS.md or src/diag.h is out of date: run tools/errcat.py", file=sys.stderr)
            return 1
        return 0
    open(path, "w", encoding="utf-8").write(text)
    if hpath != os.devnull:
        open(hpath, "w", encoding="utf-8").write(header)
    print(f"errcat: {kinds['error']} errors, {kinds['warning']} warnings, {len(dynamic)} built at run time -> {path}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
