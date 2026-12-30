#!/usr/bin/env python3
"""The metamorphic escape test (TESTING 3): one escape, presented differently.

Every line of tests/check/*.gx and tests/core/g/*.gx that gxc refuses with an
escape code (E20xx) is rewritten: each expression on it, one at a time, is
replaced by a form with the same value (through an if, a match, an or, a !T,
a generic, a literal, a name). The line must stay refused.
A rewrite gxc can't compile for another reason (a type error, say) says
nothing and is only counted. One whose error moves to a line that had none is
still refused. A rewrite that loses the line's escape error otherwise is a
gap: it must be listed in tests/meta.expected, with why, or the test fails.
A new accepted gap with a main is built (-P, AddressSanitizer) and run.
Holes 7 (a !T result) and 8 (a match expression) were each such a gap.

A second pass rewrites the other lines of the files about what a local holds
(FACTS), in the forms that give a value a place that starts at no local
(CARRIERS): what an earlier line does is part of why a later one is refused,
so every refused line must stay refused. Hole 11 was such a gap. (All files
would find more of the two known classes in tests/meta.expected, at four times
the first pass's time.)

  usage: python3 -I tests/meta.py [--gxc PATH] [--update] [--keep DIR]
"""
import argparse
import concurrent.futures
import os
import re
import shutil
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SOURCES = ('tests/check', 'tests/core/g')
EXPECTED = os.path.join(ROOT, 'tests', 'meta.expected')

# appended to the rewritten file, so no line moves
HELPERS = '''
fn gxm_yes() bool { return true }
fn gxm_id[GxmT](gxm_x GxmT) GxmT { return gxm_x }
fn gxm_opt[GxmT](gxm_x GxmT) ?GxmT { return gxm_x }
fn gxm_res[GxmT](gxm_x GxmT) !GxmT { return gxm_x }
'''

HEADER = '''# Rewrites of refused lines that gxc is known not to refuse (tests/meta.py).
# Each block says why; a new line here needs its own reason. --update rewrites
# the list and keeps the reasons it knows.

'''

# name: the expression that replaces E
VALUE = {
    'if': 'if gxm_yes() {{ {e} }} else {{ {e} }}',
    'match': 'match 1 {{ 1 {{ {e} }}; else {{ {e} }} }}',
    'or': 'gxm_opt({e}) or {{ {e} }}',
    'result': 'gxm_res({e}) or {{ panic("gxm") }}',
    'generic': 'gxm_id({e})',
    'literal': '[{e}][0]',
}
# the same, through a name declared just before, on the same line
NAMED = ['name'] + ['name-' + f for f in ('if', 'match', 'or', 'result')]
FORMS = list(VALUE) + NAMED
# the second pass: on a line with no escape error
CARRIERS = ['if', 'literal', 'generic']
OTHER = ['other-' + f for f in CARRIERS]
FACTS = re.compile(r'(carrier|held|keepmut|older|storealias)')
# a line no expression can be rewritten on
DECL = re.compile(r'\s*(//|fn\b|import\b|struct\b|enum\b|interface\b|#)')

TOKEN = re.compile(r'''
    (?P<space>\s+) | (?P<comment>//.*) |
    (?P<str>"(?:\$\{(?:[^{}]|\{[^{}]*\})*\}|\\.|[^"\\])*") | (?P<char>'(?:\\.|[^'\\])+') |
    (?P<num>\d[\w.]*?(?=\.\.|[^\w.]|$)) | (?P<id>[A-Za-z_]\w*) |
    (?P<op>\.\.|:=|==|!=|<=|>=|&&|\|\||\+=|-=|\*=|/=|\+\+|--|<<|>>|.)''', re.X)

KEYWORDS = set('fn if else for in return match mut pool spawn taskgroup defer break continue '
               'struct enum import interface select or into keep const pub type'.split())
# names that are no value by themselves
NOT_VALUES = KEYWORDS | set('int bool string f64 f32 u8 u16 u32 u64 i8 i16 i32 i64 void '
                            'true false none _ C map chan list slab cell'.split())
OPEN = {'(': ')', '[': ']', '{': '}'}


def tokens(line):
    return [(m.lastgroup, m.group(), m.start(), m.end()) for m in TOKEN.finditer(line)
            if m.lastgroup not in ('space', 'comment')]


def matching(toks, i):
    """index of the token closing the bracket at i, or None"""
    stack = []
    for j in range(i, len(toks)):
        t = toks[j][1]
        if t in OPEN:
            stack.append(OPEN[t])
        elif stack and t == stack[-1]:
            stack.pop()
            if not stack:
                return j
    return None


def expressions(line):
    """(start, end) of every postfix expression on the line that could be a value"""
    toks = tokens(line)
    found = []
    # what is assigned to names a place, not a value: nothing left of the =
    depth, first = 0, 0
    for i, t in enumerate(toks):
        depth += (t[1] in '([') - (t[1] in ')]')
        if not depth and t[1] in ('=', ':=', '+=', '-=', '*=', '/=', '++', '--'):
            first = i + 1
    for i, (kind, text, start, end) in enumerate(toks):
        if i < first:
            continue
        prev = toks[i - 1][1] if i else ''
        j = i
        if prev == '&':
            continue
        if kind == 'id' and text not in NOT_VALUES and prev != '.':
            pass
        elif kind == 'str':
            pass
        elif text == '[' and (not i or prev in ('(', ',', '=', ':=', ':', 'return', '{')):
            j = matching(toks, i)
            if j is None:
                continue
        elif text == '&' and (not i or prev in ('(', ',', '=', ':=', ':', 'return', '{', '[')):
            j = i + 1
            if j >= len(toks) or toks[j][0] != 'id':
                continue
        else:
            continue
        # every prefix of the postfix chain: x, x.f, x.f(a), x.f(a)[0], ...
        while True:
            after = toks[j + 1][1] if j + 1 < len(toks) else ''
            called = after == '(' and toks[j + 1][2] == toks[j][3]
            if not called:  # a callee alone is left as it is
                found.append((start, toks[j][3]))
            if after == '.' and j + 2 < len(toks) and toks[j + 2][0] == 'id':
                j += 2
            elif after in ('(', '[', '{') and (after != '{' or toks[j + 1][2] == toks[j][3]):
                k = matching(toks, j + 1)
                if k is None:
                    break
                j = k
            elif after == '?':
                j += 1
            else:
                break
    return sorted(set(found))


def rewrite(line, span, form):
    a, b = span
    e = line[a:b]
    if form in VALUE:
        return line[:a] + VALUE[form].format(e=e) + line[b:]
    head = line[:len(line) - len(line.lstrip())]
    if not head or re.match(r'\s*(else|\}|fn\b|\w+\s*\{)', line):
        return None  # no statement can go before it
    value = VALUE[form[5:]].format(e=e) if form != 'name' else e
    return '%smut gxm_v := %s; %s' % (head, value, (line[:a] + 'gxm_v' + line[b:])[len(head):])


def check(gxc, path):
    """(lines with an escape error: {line: codes}, other error codes, status)"""
    r = subprocess.run([gxc, '-o', os.devnull, path], capture_output=True, text=True, timeout=60)
    esc, other = {}, set()
    for m in re.finditer(r'^(.*?):(\d+):\d+: error: .*\[(E\d+)\]$', r.stderr, re.M):
        if m[3].startswith('E2'):
            if os.path.basename(m[1]) == os.path.basename(path):
                esc.setdefault(int(m[2]), set()).add(m[3])
        else:
            other.add(m[3])
    if r.returncode not in (0, 1):
        other.add('status %d' % r.returncode)
    return esc, other, r.returncode


def run_one(job):
    gxc, work, rel, n, lines, codes, refused, span, form, serial = job
    baseline = set(refused)
    new = rewrite(lines[n - 1], span, form)
    if new is None:
        return None
    # beside the original, so its imports resolve; the copy of the tree is the test's own
    path = os.path.join(work, 'src', os.path.dirname(rel), 'gxm%d_%s' % (serial, os.path.basename(rel)))
    with open(path, 'w') as f:
        f.write('\n'.join(lines[:n - 1] + [new] + lines[n:]) + HELPERS)
    esc, other, status = check(gxc, path)
    if other:
        result = 'inapplicable'
    elif form in CARRIERS and not codes:  # the second pass: line n had no error
        lost = baseline - set(esc)
        result = 'refused' if not lost else 'moved' if set(esc) - baseline else 'gap'
        codes = {c for k in lost for c in refused[k]}
        form = 'other-' + form
    elif n in esc:
        result = 'refused'
    elif set(esc) - baseline:
        result = 'moved'
    else:
        result = 'gap'
    if result != 'gap':
        os.remove(path)
    key = '%s %s %s `%s` in `%s`' % (rel, ','.join(sorted(codes)), form,
                                     lines[n - 1][span[0]:span[1]],
                                     lines[n - 1].split('//')[0].strip())
    return result, form, key, path, status


def sanitizer():
    """a C compiler that builds with AddressSanitizer, or None"""
    with tempfile.TemporaryDirectory() as d:
        src = os.path.join(d, 'p.c')
        with open(src, 'w') as f:
            f.write('int main(void) { return 0; }\n')
        for cc in (os.environ.get('CC', 'cc'), 'clang', 'gcc'):
            if shutil.which(cc) and not subprocess.run([cc, '-fsanitize=address', '-o', src + '.out', src],
                                                       capture_output=True).returncode:
                return cc
    return None


def run_gap(gxc, path):
    """what an accepted rewrite does when run: a panic of -P or a sanitizer's report is an escape"""
    cc = sanitizer()
    if not cc:
        return 'not run: no C compiler builds with AddressSanitizer'
    c = path + '.c'
    if subprocess.run([gxc, '-P', '-o', c, path], capture_output=True).returncode:
        return 'not run: gxc -P refuses it'
    with open(c) as f:
        libs = [w for w in f.readline().split() if w.startswith('-l') or w == '-pthread']
    r = subprocess.run([cc, '-g', '-fsanitize=address,undefined', '-fno-sanitize-recover=all', '-w', '-pthread',
                        '-o', path + '.bin', c] + libs, capture_output=True, text=True)
    if r.returncode:
        return 'not run: it does not link (no main?)'
    try:
        r = subprocess.run([path + '.bin'], capture_output=True, text=True, errors='replace', timeout=20)
    except subprocess.TimeoutExpired:
        return 'no end in 20 s'
    m = re.search(r'ERROR: \w+Sanitizer: \S+|runtime error: .*|panic: .*', r.stderr)
    return m[0] if m else 'exit %d, no memory error seen' % r.returncode


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--gxc', default=os.path.join(ROOT, 'gxc'))
    ap.add_argument('--update', action='store_true', help='rewrite tests/meta.expected')
    ap.add_argument('--keep', help='leave the rewritten files that are gaps here')
    args = ap.parse_args()
    gxc = os.path.abspath(args.gxc)
    work = os.path.abspath(args.keep) if args.keep else tempfile.mkdtemp(prefix='gxmeta.')
    jobs, nsites, nfiles = [], 0, 0
    for d in SOURCES:
        shutil.copytree(os.path.join(ROOT, d), os.path.join(work, 'src', d), symlinks=True)
        for name in sorted(os.listdir(os.path.join(ROOT, d))):
            if not name.endswith('.gx'):
                continue
            rel = d + '/' + name
            path = os.path.join(work, 'src', rel)
            esc = check(gxc, path)[0]
            if not esc:
                continue
            with open(path) as f:
                lines = f.read().rstrip('\n').split('\n')
            # the helpers alone must change nothing
            probe = path + '.probe.gx'
            with open(probe, 'w') as f:
                f.write('\n'.join(lines) + HELPERS)
            if set(check(gxc, probe)[0]) != set(esc):
                sys.exit('meta: %s: appending the helpers changes its errors' % rel)
            os.remove(probe)
            nfiles += 1
            for n, codes in sorted(esc.items()):
                nsites += 1
                for span in expressions(lines[n - 1]):
                    for form in FORMS:
                        jobs.append((gxc, work, rel, n, lines, codes, esc, span, form, len(jobs)))
            for n, line in enumerate(lines if FACTS.match(name) else [], 1):
                if n in esc or DECL.match(line):
                    continue
                for span in expressions(line):
                    for form in CARRIERS:
                        jobs.append((gxc, work, rel, n, lines, set(), esc, span, form, len(jobs)))
    with concurrent.futures.ThreadPoolExecutor(os.cpu_count()) as pool:
        results = [r for r in pool.map(run_one, jobs) if r]
    count = {f: {'refused': 0, 'moved': 0, 'inapplicable': 0, 'gap': 0} for f in FORMS + OTHER}
    gaps = {}
    for result, form, key, path, status in results:
        count[form][result] += 1
        if result == 'gap':
            gaps[key] = (path, status)
    print('meta: %d files, %d refused lines, %d rewrites' % (nfiles, nsites, len(results)))
    for f in FORMS + OTHER:
        print('  %-12s refused %5d  moved %4d  gap %4d  inapplicable %5d' %
              (f, count[f]['refused'], count[f]['moved'], count[f]['gap'], count[f]['inapplicable']))
    expected = {}
    if os.path.exists(EXPECTED):
        why, open_block = '', False  # a reason: the comment lines just above
        with open(EXPECTED) as f:
            for line in f.read().split('\n'):
                if line.startswith('#'):
                    why = why + '\n' + line if open_block else line
                    open_block = True
                    continue
                open_block = False
                if line:
                    expected[line] = why
                else:
                    why = '# untriaged'
    if args.update:
        with open(EXPECTED, 'w') as f:
            f.write(HEADER)
            last = None
            for key in sorted(gaps, key=lambda k: (expected.get(k, '# untriaged'), k)):
                why = expected.get(key, '# untriaged')
                if why != last:
                    f.write('%s\n' % why)
                    last = why
                f.write(key + '\n')
        print('meta: wrote %d gaps to tests/meta.expected' % len(gaps))
        return 0
    bad = 0
    dead = [f for f in FORMS + OTHER if not count[f]['refused']]
    if dead:
        print('meta: no rewrite of these forms compiled and stayed refused: %s' % ' '.join(dead))
        bad = 1
    for key in sorted(set(gaps) - set(expected)):
        path, status = gaps[key]
        print('meta: GAP (%s): %s' % ('ACCEPTED' if status == 0 else 'line no longer refused', key))
        if status == 0:
            print('      run: %s' % run_gap(gxc, path))
        if args.keep:
            print('      ' + path)
        bad = 1
    for key in sorted(set(expected) - set(gaps)):
        print('meta: listed in tests/meta.expected but no longer a gap: %s' % key)
        bad = 1
    if not args.keep:
        shutil.rmtree(work)
    if not bad:
        print('meta: ok (%d known gaps)' % len(gaps))
    return bad


if __name__ == '__main__':
    sys.exit(main())
