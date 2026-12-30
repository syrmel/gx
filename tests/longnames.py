#!/usr/bin/env python3
"""tests/longnames.py OUTDIR [PER]: for each tests/{parse,check}/*_fail.gx, write
variants whose names are as long as the language allows (255 bytes), for
tests/longnames.sh. Names are padded with underscores, so two names stay
different. Per program: PER (default 4) variants that grow one name each (spread
over the program's names), one that grows every name to 255 bytes, one that
grows every name to 64 (many mid-size names in one message). Strings and
comments are left alone."""
import glob, os, re, sys

out = sys.argv[1]
per = int(sys.argv[2]) if len(sys.argv) > 2 else 4
kw = set(re.findall(r'X\(\w+, "([a-z]\w*)"\)', open("src/lex.h").read()))
if len(kw) < 20:
    sys.exit("longnames: keyword table not found in src/lex.h")
tok = re.compile(r'//[^\n]*|/\*.*?\*/|"(?:\\.|[^"\\\n])*"|`[^`]*`|\'(?:\\.|[^\'\\\n])*\'|[A-Za-z_]\w*', re.S)


def grow(text, pick, size):
    def f(m):
        t = m.group(0)
        if not (t[0].isalpha() or t[0] == "_") or t in kw or t not in pick:
            return t
        return t.ljust(size, "_")
    return tok.sub(f, text)


n = 0
for path in sorted(glob.glob("tests/parse/*_fail.gx") + glob.glob("tests/check/*_fail.gx")):
    text = open(path).read()
    names = []
    for m in tok.finditer(text):
        t = m.group(0)
        if (t[0].isalpha() or t[0] == "_") and t not in kw and t not in names and len(t) < 64:
            names.append(t)
    if not names:
        continue
    base = os.path.basename(path)[:-3]
    step = max(1, len(names) // per)
    variants = [({names[i]}, 255) for i in range(0, len(names), step)][:per]
    variants += [(set(names), 255), (set(names), 64)]
    for j, (pick, size) in enumerate(variants):
        open(f"{out}/{base}.{j}.gx", "w").write(grow(text, pick, size))
        n += 1
print(n)
