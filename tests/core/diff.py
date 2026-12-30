#!/usr/bin/env python3
"""Differential test: the model's checker against gxc, on the same programs.

  diff.py [--source enum|fuzz|cases|vars|...] [--every K] [--n N] [--out DIR] [--harm K] [--gxc PATH]
          [--expected FILE] [--seed S]

Each core program is emitted as G (emit.py), checked by gxc, and classified by what the model
says (accepted: it runs; refused) and what gxc says (accepts; refuses with an escape rule E20xx;
refuses with another code: the emitter's fault, which should not happen to a program the model
accepts). The two disagreements that matter:
  gxc refuses, model accepts   gxc is stricter: counted by code
  gxc accepts, model refuses   built with -P and AddressSanitizer and run: a harm is a hole in gxc;
                               clean is a count (the core is stricter)
Reproducers go to --out. With --expected FILE (lines `class  reason`), a class not listed there
is a failure, as is any harm.
--jobs J splits the sampled programs over J forked workers (the k-th sampled one to worker k mod J),
each with its own temporary directory; the report is the same for every J (not with --refused-harm,
whose 1-in-K counts by programs gxc refuses).
"""
import argparse
import collections
import concurrent.futures
import itertools
import multiprocessing
import os
import re
import shutil
import subprocess
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import core  # noqa: E402
import emit  # noqa: E402


def sources(kind, args):
    if kind == 'cases':
        import glob
        for f in sorted(glob.glob(os.path.join(os.path.dirname(os.path.abspath(__file__)), 'cases', '*.core'))):
            yield os.path.basename(f), core.Parser(open(f).read()).program()
    elif kind == 'loops':
        ec = core.Enum(arity=1, b1=2, b2=1, pool_len=1, per_sig=1, types=core.COLLS)
        libc = ec.library()
        yield from ((('loop%d' % i), p) for i, p in enumerate(core.loop_programs(ec, libc)))
    elif kind == 'views':
        ec = core.Enum(arity=1, b1=2, b2=1, pool_len=1, per_sig=1, types=core.COLLS)
        libc = ec.library()
        yield from ((('view%d' % i), p) for i, p in enumerate(core.view_programs(ec, libc)))
    elif kind == 'vars':
        yield from ((('var%d' % i), p) for i, p in enumerate(core.var_programs(core.Enum())))
    elif kind == 'k':
        yield from ((('k%d' % i), p) for i, p in enumerate(core.k_programs(core.Enum(b2=2))))
    elif kind == 'par':
        e = core.Enum(arity=1, b1=2, b2=1, pool_len=1, per_sig=1)
        lib = e.library()
        ec = core.Enum(arity=1, b1=2, b2=1, pool_len=1, per_sig=1, types=core.COLLS)
        libc = ec.library()
        yield from ((('par%d' % i), p) for i, p in enumerate(
            itertools.chain(core.par_programs(e, lib), core.par_programs(ec, libc), core.k_programs(core.Enum(b2=2)),
            core.loop_programs(ec, libc), core.view_programs(ec, libc))))
    elif kind == 'str':  # strings (3.19): the same phases as the search
        es = core.Enum(arity=1, b1=2, b2=1, pool_len=1, per_sig=1, types=core.STRS)
        libs = es.library()
        yield from ((('str%d' % i), p) for i, p in enumerate(itertools.chain(
            es.programs(libs), core.chain_programs(es, libs), core.task_programs(es, libs))))
    elif kind == 'owners':  # owners (3.20): a map of strings, which copies, and a list of them, which does not
        eo = core.Enum(arity=2, b1=2, b2=1, pool_len=1, per_sig=1, types=core.OWNS, pairs=('OS', 'QS'))
        libo = eo.library()
        yield from ((('own%d' % i), p) for i, p in enumerate(itertools.chain(
            eo.programs(libo), core.chain_programs(eo, libo))))
    elif kind == 'tasks':
        e = core.Enum(arity=1, b1=2, b2=1, pool_len=1, per_sig=1)
        lib = e.library()
        yield from ((('task%d' % i), p) for i, p in enumerate(core.task_programs(e, lib)))
    elif kind == 'fuzz':
        for seed in range(args.seed, args.seed + 10 ** 9):
            yield 'fuzz%d' % seed, core.Gen(seed).program()
    else:
        e = core.Enum(arity=1, b1=2, b2=1, pool_len=1, per_sig=1)
        lib = e.library()
        ec = core.Enum(arity=1, b1=2, b2=1, pool_len=1, per_sig=1, types=core.COLLS)  # collections (E4)
        libc = ec.library()
        yield from ((('enum%d' % i), p) for i, p in enumerate(itertools.chain(
            e.programs(lib), core.chain_programs(e, lib), core.hof_programs(e, lib),
            ec.programs(libc), core.chain_programs(ec, libc), core.task_programs(e, lib),
            core.par_programs(e, lib), core.par_programs(ec, libc), core.k_programs(core.Enum(b2=2)))))


def run(cmd, **kw):
    return subprocess.run(cmd, capture_output=True, text=True, timeout=30, **kw)


def gxc_verdict(gxc, path):
    r = run([gxc, path])
    if r.returncode == 0:
        return 'accept', ''
    m = re.search(r'\[(E\d+)\]', r.stderr)
    return ('refuse', m.group(1) if m else 'E????'), r.stderr.splitlines()[0] if r.stderr else ''


def harm(gxc, path, tmp, off=False):
    """build with -P and run (GX_POOL_DEBUG=1), then with AddressSanitizer: what caught it, or ''.
    off: with every escape error off (GXC_MUTATE=all), for a program gxc refuses"""
    c = os.path.join(tmp, 'h.c')
    r = run([gxc, '-P', path], env=dict(os.environ, GXC_MUTATE='all') if off else None)
    if r.returncode:
        return ''
    if 'parallel(' in open(path).read():  # workers on threads: a data race is what rule 10 is for
        c2 = os.path.join(tmp, 'ht.c')
        r2 = run([gxc, path], env=dict(os.environ, GXC_MUTATE='all') if off else None)
        if r2.returncode == 0:
            open(c2, 'w').write(r2.stdout)
            et = os.path.join(tmp, 'ht')
            if run(['clang', '-std=c11', '-w', '-g', '-fsanitize=thread', '-pthread', '-o', et, c2, '-lm']).returncode == 0:
                r3 = run([et], stdin=subprocess.DEVNULL)
                if 'WARNING: ThreadSanitizer' in r3.stderr:
                    return 'tsan'
    open(c, 'w').write(r.stdout)
    exe = os.path.join(tmp, 'h')
    if run(['cc', '-std=c11', '-w', '-o', exe, c, '-lm', '-lpthread']).returncode == 0:
        env = dict(os.environ, GX_POOL_DEBUG='1')
        r = run([exe], env=env, stdin=subprocess.DEVNULL)
        if 'provenance' in r.stderr:
            return '-P'
    clang = subprocess.run(['sh', '-c', 'command -v clang'], capture_output=True, text=True).stdout.strip()
    if clang:
        exe2 = os.path.join(tmp, 'ha')
        if run([clang, '-std=c11', '-w', '-g', '-fsanitize=address', '-o', exe2, c, '-lm', '-lpthread']).returncode == 0:
            r = run([exe2], stdin=subprocess.DEVNULL, env=dict(os.environ, ASAN_OPTIONS='detect_leaks=0'))  # (a panic leaves leaks: no harm)
            if r.returncode != 0 and 'AddressSanitizer' in r.stderr:
                return 'asan'
    return ''


def work(a, w, jobs):
    """the programs k of the sampled ones with k mod jobs == w. -> the counts, examples (with their
    number k), skips, harms (with k), refused counts, reasons, and how many were sampled"""
    cnt = collections.Counter()
    ex = collections.defaultdict(list)
    skips = collections.Counter()
    harms = []
    refused_run = collections.Counter()
    nref = 0
    reasons = collections.Counter()
    tmp = tempfile.mkdtemp()
    seen = 0
    for i, (name, prog) in enumerate(sources(a.source, a)):
        if i % a.every != a.offset:
            continue
        if seen >= a.n:
            break
        seen += 1
        if (seen - 1) % jobs != w:
            continue
        try:
            prog, text = emit.emit(prog)
        except emit.Skip as e:
            skips[str(e.args[0]).split()[0]] += 1
            continue
        v, d = core.verdict(prog)
        if v == 'illtyped':
            skips['illtyped'] += 1
            continue
        path = os.path.join(tmp, 'p.gx')
        open(path, 'w').write(text)
        g, msg = gxc_verdict(a.gxc, path)
        macc = v in ('ok', 'panic', 'FAULT', 'K2')
        if g == 'accept':
            gc = 'gxc-accepts'
        elif g[1].startswith('E20'):
            gc = 'gxc-escape-%s' % g[1]
        else:
            gc = 'gxc-other-%s' % g[1]
        cls = ('model-accepts' if macc else 'model-refuses') + ' ' + gc
        if not macc and g == 'accept':
            reasons[re.sub(r'rank \d+|-?\d+|\b[pvyx]\w*\d+\b|\bp\d\b', '#', d)[:90]] += 1
        cnt[cls] += 1
        h = ''
        if g == 'accept' and (not macc or (a.harm and seen % a.harm == 0)):
            h = harm(a.gxc, path, tmp)
            if h:
                cnt['HARM ' + cls + ' ' + h] += 1
                harms.append((seen, name, cls, h, text, core.show(prog)))
        if g != 'accept' and macc and g[1].startswith('E20') and g[1] != 'E2007' and a.core_harm:
            h = harm(a.gxc, path, tmp, off=True)  # the model accepts what gxc refuses: does it do harm?
            if h:
                cnt['COREHARM ' + cls + ' ' + h] += 1
                harms.append((seen, name, 'core: ' + cls, h, text, core.show(prog)))
        if g != 'accept' and g[1].startswith('E20') and g[1] != 'E2007' and a.refused_harm and nref % a.refused_harm == 0:
            h2 = harm(a.gxc, path, tmp, off=True)  # a program gxc refuses, with its escape errors off
            refused_run['harm' if h2 else 'clean'] += 1
            if not h2 and macc:
                refused_run['clean, model accepts'] += 1
        if g != 'accept' and g[1].startswith('E20') and g[1] != 'E2007':
            nref += 1
        if len(ex[cls]) < a.show or (cls.startswith('model-accepts gxc-other') and len(ex[cls]) < 10):
            ex[cls].append((seen, name, msg, text, core.show(prog)))
    shutil.rmtree(tmp, ignore_errors=True)
    return cnt, ex, skips, harms, refused_run, reasons, seen


_ARGS = None  # what the forked workers run with


def _worker(w):
    return work(_ARGS, w, _ARGS.jobs)


def main(argv):
    ap = argparse.ArgumentParser()
    ap.add_argument('--source', default='enum', help='enum, fuzz, cases, str, owners, tasks, par, k, loops, views or vars')
    ap.add_argument('--every', type=int, default=1)
    ap.add_argument('--offset', type=int, default=0, help='with --every K: the program taken of each K (to run K shards)')
    ap.add_argument('--n', type=int, default=1000)
    ap.add_argument('--seed', type=int, default=1)
    ap.add_argument('--out', default=None)
    ap.add_argument('--harm', type=int, default=20, help='also build and run 1 in K programs both accept')
    ap.add_argument('--gxc', default=os.environ.get('GXC', './gxc'))
    ap.add_argument('--expected', default=None)
    ap.add_argument('--core-harm', type=int, default=1, help='run what the model accepts and gxc refuses, escape errors off')
    ap.add_argument('--refused-harm', type=int, default=0, help='run 1 in K of what gxc refuses (escape rules) with the escape errors off: how many do harm')
    ap.add_argument('--jobs', type=int, default=1, help='worker processes (the report is the same for any number)')
    ap.add_argument('--show-reasons', action='store_true')
    ap.add_argument('--show', type=int, default=3, help='examples kept per class')
    a = ap.parse_args(argv)
    if a.jobs > 1 and a.refused_harm:
        ap.error('--jobs and --refused-harm do not go together')
    if a.jobs <= 1:
        parts = [work(a, 0, 1)]
    else:
        global _ARGS
        _ARGS = a
        sys.stdout.flush()
        with concurrent.futures.ProcessPoolExecutor(a.jobs, mp_context=multiprocessing.get_context('fork')) as pool:
            parts = list(pool.map(_worker, range(a.jobs)))
    cnt = collections.Counter()
    ex = collections.defaultdict(list)
    skips = collections.Counter()
    harms = []
    refused_run = collections.Counter()
    reasons = collections.Counter()
    seen = 0
    for p_cnt, p_ex, p_skips, p_harms, p_refused, p_reasons, p_seen in parts:
        cnt.update(p_cnt)
        skips.update(p_skips)
        refused_run.update(p_refused)
        reasons.update(p_reasons)
        harms += p_harms
        seen = max(seen, p_seen)
        for cls, xs in p_ex.items():
            ex[cls] += xs
    harms.sort(key=lambda x: x[0])
    harms = [h[1:] for h in harms]
    for cls in ex:  # the first ones in program order, as one process keeps them
        ex[cls].sort(key=lambda x: x[0])
        ex[cls] = [x[1:] for x in ex[cls][:10 if cls.startswith('model-accepts gxc-other') else a.show]]
    print('programs: %d sampled, skipped %s' % (seen, dict(skips)))
    for k in sorted(cnt):
        print('%8d  %s' % (cnt[k], k))
    if a.refused_harm:
        tot = refused_run['harm'] + refused_run['clean']
        print('gxc refuses by an escape rule (not exclusivity): %d programs run with the escape errors off: '
              '%d do harm under -P or AddressSanitizer, %d run clean (%d of those the model accepts)' % (
                  tot, refused_run['harm'], refused_run['clean'], refused_run['clean, model accepts']))
    if a.show_reasons:
        print('model-refuses gxc-accepts, by the model\'s reason:')
        for k, n in reasons.most_common(15):
            print('%8d  %s' % (n, k))
    if a.out:
        os.makedirs(a.out, exist_ok=True)
        for cls, xs in ex.items():
            for name, msg, text, ctext in xs:
                base = os.path.join(a.out, re.sub(r'\W+', '_', cls) + '_' + name)
                open(base + '.gx', 'w').write('// ' + msg + '\n' + text)
                open(base + '.core.txt', 'w').write(ctext + '\n')
        for name, cls, h, text, ctext in harms[:20]:
            base = os.path.join(a.out, 'HARM_' + re.sub(r'\W+', '_', cls) + '_' + name)
            open(base + '.gx', 'w').write('// harm: %s\n' % h + text)
            open(base + '.core.txt', 'w').write(ctext + '\n')
    bad = 0
    if sum(cnt.values()) == 0:  # every program skipped, or none sampled: nothing was compared
        print('FAIL: no program was compared (%d sampled, skipped %s)' % (seen, dict(skips)))
        bad = 1
    if harms:
        print('FAIL: %d programs did harm at run time (see --out): HARM = gxc accepts what the model refuses; '
              'COREHARM = the model accepts what gxc refuses' % len(harms))
        bad = 1
    if a.expected:
        import fnmatch
        listed = [ln.split(None, 2)[:2] for ln in open(a.expected) if ln.strip() and not ln.startswith('#')]
        pats = [x[0] + ' ' + x[1] for x in listed]
        for k in cnt:
            if k.startswith('HARM'):
                continue
            if not any(fnmatch.fnmatch(k, pt) for pt in pats):
                print('FAIL: class not in %s: %s' % (a.expected, k))
                bad = 1
    return bad


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
