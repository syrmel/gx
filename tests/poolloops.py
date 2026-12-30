#!/usr/bin/env python3
"""Experiment: what if a loop the growth lint flags
(W1004) were a pool by default? Wrap each flagged loop's body in pool { },
recompile, and count what the escape rules then refuse.
usage: poolloops.py GXC OUTDIR FILE..."""
import os, re, subprocess, sys, collections

def match_brace(src, i):
    """index of the } matching the { at src[i], skipping strings, chars, comments"""
    depth, n = 0, len(src)
    while i < n:
        c = src[i]
        if c == '/' and src[i:i+2] == '//':
            i = src.index('\n', i) if '\n' in src[i:] else n
            continue
        if c == '"':
            i += 1
            interp = 0
            while i < n and (src[i] != '"' or interp):
                if src[i] == '\\':
                    i += 1
                elif src[i:i+2] == '${':
                    interp += 1; i += 1
                elif src[i] == '}' and interp:
                    interp -= 1
                i += 1
        elif c == "'":
            i += 1
            while i < n and src[i] != "'":
                if src[i] == '\\':
                    i += 1
                i += 1
        elif c == '{':
            depth += 1
        elif c == '}':
            depth -= 1
            if depth == 0:
                return i
        i += 1
    return -1

def run(gxc, path):
    p = subprocess.run([gxc, path], stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, text=True)
    return p.returncode, p.stderr

def main():
    gxc, out = sys.argv[1], sys.argv[2]
    stats = collections.Counter(); codes = collections.Counter(); rows = []
    for f in sys.argv[3:]:
        rc, err = run(gxc, f)
        if rc != 0:
            continue
        base = os.path.basename(f)
        lines = sorted({int(m.group(1)) for m in re.finditer(r'^%s:(\d+):\d+: warning: this loop allocates' % re.escape(f), err, re.M)}, reverse=True)
        stats['programs'] += 1
        if not lines:
            continue
        stats['programs with flagged loops'] += 1
        stats['flagged loops'] += len(lines)
        src = open(f).read()
        starts = [0]
        for m in re.finditer('\n', src):
            starts.append(m.end())
        ok = True
        for ln in lines:  # bottom up, so earlier offsets stay valid
            a = starts[ln - 1]
            eol = src.index('\n', a)
            ob = src.rfind('{', a, eol)
            if ob < 0:
                ok = False; break
            cb = match_brace(src, ob)
            if cb < 0:
                ok = False; break
            src = src[:ob + 1] + ' pool {' + src[ob + 1:cb] + '} ' + src[cb:]
        if not ok:
            stats['could not rewrite'] += 1
            continue
        d = os.path.join(out, os.path.dirname(f)); os.makedirs(d, exist_ok=True)
        g = os.path.join(d, base)
        # keep imports resolving: write next to a copy of the directory's other files
        for other in os.listdir(os.path.dirname(f) or '.'):
            o = os.path.join(os.path.dirname(f) or '.', other)
            if os.path.isfile(o) and not os.path.exists(os.path.join(d, other)):
                try:
                    os.symlink(os.path.abspath(o), os.path.join(d, other))
                except OSError:
                    pass
        if os.path.islink(g):
            os.unlink(g)
        open(g, 'w').write(src)
        rc2, err2 = run(gxc, g)
        errs = re.findall(r': error: .*\[(E\d+)\]', err2)
        if rc2 == 0:
            stats['compile as they are'] += 1
            left = len(re.findall(r'warning: this loop allocates', err2))
            stats['flagged loops left after'] += left
            rows.append((f, len(lines), 'ok', ''))
        else:
            stats['refused'] += 1
            stats['errors'] += len(errs)
            for c in errs:
                codes[c] += 1
            rows.append((f, len(lines), 'refused', ' '.join('%s x%d' % kv for kv in collections.Counter(errs).items())))
    for k, v in stats.items():
        print('%-32s %d' % (k, v))
    print('codes:', ', '.join('%s %d' % kv for kv in codes.most_common()))
    for r in rows:
        print('%-40s %2d loops  %-8s %s' % r)

main()
