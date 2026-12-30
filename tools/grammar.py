#!/usr/bin/env python3
"""tools/grammar.ebnf: read it, recognise token streams with it, generate sentences from it,
and print it as the document docs/GRAMMAR.md.

  grammar.py check [FILE]      FILE (default stdin): `gxc -t` output; exit 1 if not in the grammar
  grammar.py gen N [SEED [BUDGET]]  N random sentences (about BUDGET tokens), each a source text, separated by lines '=== SEED'
  grammar.py mutants N [SEED]  N mutated sentences the grammar still accepts
  grammar.py rejected N [SEED] N mutated sentences the grammar rejects
  grammar.py render            the markdown of docs/GRAMMAR.md
  grammar.py parsefns          the functions of src/parse.c the productions name (@parse)
  grammar.py rules             the production names

Notation: see the head of tools/grammar.ebnf."""
import os
import random
import re
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
CLASSES = {'IDENT', 'INT', 'FLOAT', 'STRING', 'CHAR', 'SEMI', 'SETTING', 'PATH', 'INCLUDE', 'LINK', 'CBLOCK'}
SAMPLES = {'INT': '1', 'FLOAT': '1.5', 'STRING': '"s"', 'CHAR': "'c'", 'SEMI': ';',
           'SETTING': '#stdout line\n', 'PATH': '"imp.gx"', 'INCLUDE': '#include <stdint.h>\n',
           'LINK': '#link m\n', 'CBLOCK': 'C { }'}


# ------------------------------------------------------------------ reading
def lex_ebnf(text):
    out = []
    for ln in text.splitlines():
        ln = ln.rstrip()
        if ln.startswith('#') or not ln.strip():
            continue
        i = 0
        while i < len(ln):
            c = ln[i]
            if c.isspace():
                i += 1
            elif c == '#':
                break
            elif c in '"\'':
                j = ln.index(c, i + 1)
                out.append(('str' if c == '"' else 'soft', ln[i + 1:j]))
                i = j + 1
            elif c.isalpha() or c == '_':
                j = i
                while j < len(ln) and (ln[j].isalnum() or ln[j] in '_~!'):
                    j += 1
                out.append(('name', ln[i:j]))
                i = j
            elif c == '@':
                out.append(('ann', ln[i:].strip()))
                break
            else:
                out.append(('p', c))
                i += 1
    return out


class Rule:
    def __init__(self, name, rhs, ann, doc):
        self.name, self.rhs, self.ann, self.doc = name, rhs, ann, doc


def parse_ebnf(text):
    toks = lex_ebnf(text)
    # the comment block before each production, for the document
    docs, cur, doc_of = [], [], {}
    for ln in text.splitlines():
        if ln.startswith('#'):
            cur.append(ln[1:].strip())
        elif ln.startswith('@') or not ln.strip():
            if not ln.strip():
                cur = []
        else:
            m = re.match(r'([A-Za-z_]\w*)\s*=', ln)
            if m:
                doc_of[m.group(1)] = cur
            cur = []
    pos = 0
    rules, ann = [], []

    def peek():
        return toks[pos] if pos < len(toks) else (None, None)

    def eat(k=None, v=None):
        nonlocal pos
        t = toks[pos]
        if (k and t[0] != k) or (v and t[1] != v):
            raise SystemExit('grammar.ebnf: expected %s %s, got %s' % (k, v, t))
        pos += 1
        return t

    def alt():
        branches = [seq()]
        while peek() == ('p', '|'):
            eat()
            branches.append(seq())
        return ('alt', branches) if len(branches) > 1 else branches[0]

    def seq():
        items = []
        while peek()[0] in ('name', 'str', 'soft') or peek()[1] in ('(', '[', '{'):
            if peek()[0] == 'name' and toks[pos + 1] == ('p', '='):
                break
            items.append(item())
        return ('seq', items)

    def item():
        a = atom()
        if peek() == ('p', '+'):
            eat()
            return ('plus', a)
        return a

    def atom():
        k, v = peek()
        if k == 'name':
            eat()
            return ('tok', v) if v in CLASSES else ('ref', v)
        if k == 'str':
            eat()
            return ('tok', v)
        if k == 'soft':
            eat()
            return ('soft', v)
        if v == '(':
            eat()
            a = alt()
            eat('p', ')')
            return a
        if v == '[':
            eat()
            a = alt()
            eat('p', ']')
            return ('opt', a)
        if v == '{':
            eat()
            a = alt()
            eat('p', '}')
            return ('rep', a)
        raise SystemExit('grammar.ebnf: unexpected %s' % ((k, v),))
    while pos < len(toks):
        k, v = toks[pos]
        if k == 'ann':
            ann.append(v)
            pos += 1
            continue
        name = eat('name')[1]
        eat('p', '=')
        rhs = alt()
        eat('p', ';')
        rules.append(Rule(name, rhs, ann, doc_of.get(name, [])))
        ann = []
    return rules


def has_ref(node, name):
    t = node[0]
    if t == 'ref':
        return node[1] == name
    if t in ('seq', 'alt'):
        return any(has_ref(x, name) for x in node[1])
    if t in ('opt', 'rep', 'plus'):
        return has_ref(node[1], name)
    return False


def nolit_variant(node, nolits):
    """the node without composite literals: references to @nolit rules become X~, branches with
    a CompositeLit are dropped; X! stays as it is. None if nothing is left."""
    t = node[0]
    if t == 'ref':
        n = node[1]
        if n in ('CompositeLit', 'ListLit'):
            return None
        if n.endswith('!'):
            return ('ref', n[:-1])
        return ('ref', n + '~') if n in nolits else node
    if t == 'seq':
        items = [nolit_variant(x, nolits) for x in node[1]]
        return None if any(x is None for x in items) else ('seq', items)
    if t == 'alt':
        bs = [b for b in (nolit_variant(x, nolits) for x in node[1]) if b is not None]
        return None if not bs else (('alt', bs) if len(bs) > 1 else bs[0])
    if t in ('opt', 'rep', 'plus'):
        x = nolit_variant(node[1], nolits)
        return None if x is None else (t, x)
    return node


def strip_bang(node):
    t = node[0]
    if t == 'ref':
        return ('ref', node[1].rstrip('!'))
    if t in ('seq', 'alt'):
        return (t, [strip_bang(x) for x in node[1]])
    if t in ('opt', 'rep', 'plus'):
        return (t, strip_bang(node[1]))
    return node


def load(path=None):
    path = path or os.path.join(HERE, 'grammar.ebnf')
    rules = parse_ebnf(open(path).read())
    nolits = {r.name for r in rules if '@nolit' in r.ann}
    out = []
    for r in rules:
        out.append(Rule(r.name, strip_bang(r.rhs), r.ann, r.doc))
        if r.name in nolits:
            v = nolit_variant(r.rhs, nolits)
            if v is not None:
                out.append(Rule(r.name + '~', v, r.ann, []))
    return rules, out


# ----------------------------------------------------------------- lowering
class Grammar:
    """BNF: nonterminal -> list of productions (lists of symbols). A symbol is a nonterminal name
    (str) or a terminal ('class', NAME) / ('text', T) / ('soft', W)."""

    def __init__(self, rules):
        self.prods, self.n = {}, 0
        for r in rules:
            self.prods.setdefault(r.name, []).extend(self.alts(r.rhs))
        for nt, ps in self.prods.items():
            for p in ps:
                for s in p:
                    if isinstance(s, str) and s not in self.prods:
                        raise SystemExit('grammar.ebnf: %s uses %s, which has no production' % (nt, s))

    def fresh(self, prods):
        self.n += 1
        name = '_%d' % self.n
        self.prods[name] = prods
        return name

    def alts(self, node):
        if node[0] == 'alt':
            return [self.seq(b) for b in node[1]]
        return [self.seq(node)]

    def seq(self, node):
        items = node[1] if node[0] == 'seq' else [node]
        return [s for it in items for s in self.sym(it)]

    def sym(self, node):
        t = node[0]
        if t == 'ref':
            return [node[1]]
        if t == 'tok':
            return [('class', node[1])] if node[1] in CLASSES else [('text', node[1])]
        if t == 'soft':
            return [('soft', node[1])]
        if t == 'seq':
            return self.seq(node)
        if t == 'alt':
            return [self.fresh(self.alts(node))]
        if t == 'opt':
            return [self.fresh(self.alts(node[1]) + [[]])]
        if t == 'rep':
            n = self.fresh([])
            self.prods[n] = [[n] + self.seq(node[1]), []]
            return [n]
        if t == 'plus':
            n = self.fresh([])
            body = self.seq(node[1])
            self.prods[n] = [[n] + body, body]
            return [n]
        raise SystemExit('bad node %s' % (node,))

    def nullable(self):
        nl, ch = set(), True
        while ch:
            ch = False
            for nt, ps in self.prods.items():
                if nt not in nl and any(all(isinstance(s, str) and s in nl for s in p) for p in ps):
                    nl.add(nt)
                    ch = True
        return nl


def matches(term, tok):
    kind, v = term
    ty, tx = tok
    if kind == 'class':
        return ty == ('STRING' if v == 'PATH' else v)
    if kind == 'soft':
        return ty == 'IDENT' and tx == v
    return tx == v and ty not in CLASSES and ty != 'END'


# ----------------------------------------------------------------- recognise
def recognise(g, start, toks):
    """Earley. Returns (ok, position reached) for the token list [(type, text)]."""
    nl = g.nullable()
    sets = [dict() for _ in range(len(toks) + 1)]  # item -> True, item = (nt, prod index, dot, origin)

    def add(i, item, queue):
        if item not in sets[i]:
            sets[i][item] = True
            queue.append(item)
    q = []
    for pi in range(len(g.prods[start])):
        add(0, (start, pi, 0, 0), q)
    for i in range(len(toks) + 1):
        queue = q if i == 0 else []
        if i > 0:
            queue = list(sets[i])
        else:
            queue = list(sets[0])
        k = 0
        while k < len(queue):
            nt, pi, dot, org = queue[k]
            k += 1
            prod = g.prods[nt][pi]
            if dot < len(prod):
                s = prod[dot]
                if isinstance(s, str):
                    for pj in range(len(g.prods[s])):
                        add(i, (s, pj, 0, i), queue)
                    if s in nl:
                        add(i, (nt, pi, dot + 1, org), queue)
            else:
                for (nt2, pj, dot2, org2) in list(sets[org]):
                    p2 = g.prods[nt2][pj]
                    if dot2 < len(p2) and p2[dot2] == nt:
                        add(i, (nt2, pj, dot2 + 1, org2), queue)
        if i < len(toks):
            for (nt, pi, dot, org) in sets[i]:
                prod = g.prods[nt][pi]
                if dot < len(prod) and not isinstance(prod[dot], str) and matches(prod[dot], toks[i]):
                    sets[i + 1][(nt, pi, dot + 1, org)] = True
            if not sets[i + 1]:
                return False, i
    ok = any(nt == start and dot == len(g.prods[nt][pi]) and org == 0
             for (nt, pi, dot, org) in sets[len(toks)])
    return ok, len(toks)


def read_tokens(text):
    toks = []
    for ln in text.splitlines():
        parts = ln.split('\t')
        if len(parts) < 3:
            continue
        ty, tx = parts[1], parts[2]
        if ty == 'END':
            continue
        if ty.startswith('KW_'):
            ty = 'KW'
        toks.append((ty, tx))
    return toks


# ------------------------------------------------------------------ generate
NAMES = ['a', 'b', 'c', 'n', 'x', 'g']


def generate(g, start, rnd, budget=60):
    nl_min = {}
    ch = True
    while ch:  # shortest derivation, in tokens
        ch = False
        for nt, ps in g.prods.items():
            for p in ps:
                n = 0
                for s in p:
                    n += nl_min.get(s, 10 ** 6) if isinstance(s, str) else 1
                if n < nl_min.get(nt, 10 ** 6):
                    nl_min[nt] = n
                    ch = True
    out = []

    def expand(nt, depth):
        ps = g.prods[nt]
        if len(out) + nl_min[nt] > budget or depth > 40:
            p = min(ps, key=lambda p: sum(nl_min.get(s, 10 ** 6) if isinstance(s, str) else 1 for s in p))
        else:
            p = rnd.choice(ps)
        for s in p:
            if isinstance(s, str):
                expand(s, depth + 1)
            else:
                out.append(s)
    expand(start, 0)
    return out


def vocabulary(g):
    v = set()
    for ps in g.prods.values():
        for p in ps:
            for s in p:
                if not isinstance(s, str):
                    v.add(s)
    return sorted(v)


def to_tokens(syms, rnd):
    out = []
    for kind, v in syms:
        if kind == 'class':
            out.append((v, rnd.choice(NAMES) if v == 'IDENT' else SAMPLES[v]))
        elif kind == 'soft':
            out.append(('IDENT', v))
        else:
            out.append(('OP', v))
    return out


def mutate(toks, vocab, rnd):
    t = list(toks)
    i = rnd.randrange(len(t))
    op = rnd.choice(['del', 'dup', 'swap', 'put'])
    if op == 'del':
        del t[i]
    elif op == 'dup':
        t.insert(i, t[i])
    elif op == 'swap' and i + 1 < len(t):
        t[i], t[i + 1] = t[i + 1], t[i]
    else:
        k, v = rnd.choice(vocab)
        t[i] = to_tokens([(k, v)], rnd)[0]
    return t


def render_tokens(toks):
    return ' '.join(tx for _, tx in toks) + '\n'


def render(syms, rnd):
    ws = []
    for kind, v in syms:
        if kind == 'class':
            ws.append(rnd.choice(NAMES) if v == 'IDENT' else SAMPLES[v])
        else:
            ws.append(v)
    return ' '.join(ws) + '\n'


# ------------------------------------------------------------------ document
def fmt(node, top=False):
    t = node[0]
    if t == 'ref':
        return node[1]
    if t == 'tok':
        return '"%s"' % node[1] if node[1] not in CLASSES else node[1]
    if t == 'soft':
        return "'%s'" % node[1]
    if t == 'seq':
        return ' '.join(fmt(x) for x in node[1])
    if t == 'alt':
        s = ' | '.join(fmt(x) for x in node[1])
        return s if top else '( %s )' % s
    if t == 'opt':
        return '[ %s ]' % fmt(node[1], True)
    if t == 'rep':
        return '{ %s }' % fmt(node[1], True)
    if t == 'plus':
        return fmt(node[1]) + '+'
    return '?'


def markdown(rules):
    head = open(os.path.join(HERE, 'grammar.ebnf')).read().split('\n\n')[0]
    notation = '\n'.join(ln[2:] if ln.startswith('# ') else ln.lstrip('#') for ln in head.splitlines())
    out = ['# The grammar of G', '',
           'Generated from `tools/grammar.ebnf` by `tools/grammar.sh`; do not edit. The',
           'productions are checked against the parser both ways by `tests/grammar.sh`',
           '(`make check-grammar`): the token stream of every file of the repository that parses is',
           'recognised, and every sentence made from the grammar is parsed by `gxc -p`.',
           '', '```', notation.strip(), '```', '',
           'Each production names the function of `src/parse.c` that implements it',
           '(`@parse`) and is marked `core` if the formal core (docs/project/CORE.md,',
           'section 1) covers it.', '']
    for r in rules:
        out.append('### %s' % r.name)
        out.append('')
        for d in r.doc:
            out.append(d)
        if r.doc:
            out.append('')
        tags = [a for a in r.ann if a.startswith('@parse')]
        tags = [a.split(None, 1)[1] + '()' for a in tags]
        flags = ['core' if '@core' in r.ann else None, 'nolit variant' if '@nolit' in r.ann else None]
        flags = [f for f in flags if f]
        out.append('```')
        out.append('%s = %s ;' % (r.name, fmt(r.rhs, True)))
        out.append('```')
        meta = []
        if tags:
            meta.append('parser: `%s`' % ', '.join(tags))
        if flags:
            meta.append(', '.join(flags))
        if meta:
            out.append('')
            out.append(' · '.join(meta))
        out.append('')
    core = [r.name for r in rules if '@core' in r.ann]
    other = [r.name for r in rules if '@core' not in r.ann]
    out += ['## Coverage by the formal core', '',
            '%d productions in this grammar; %d are inside the core, %d are not.' % (
                len(rules), len(core), len(other)), '']
    if other:
        out.append('Outside the core: ' + ', '.join('`%s`' % n for n in other) + '.')
        out.append('')
    return '\n'.join(out).rstrip() + '\n'


def main(argv):
    if len(argv) < 2:
        print(__doc__)
        return 2
    rules, full = load()
    cmd = argv[1]
    if cmd == 'rules':
        print('\n'.join(r.name for r in full))
        return 0
    if cmd == 'parsefns':
        fns = sorted({a.split(None, 1)[1] for r in rules for a in r.ann if a.startswith('@parse')})
        print('\n'.join(fns))
        return 0
    if cmd == 'render':
        sys.stdout.write(markdown(rules))
        return 0
    g = Grammar(full)
    if cmd == 'check':
        text = open(argv[2]).read() if len(argv) > 2 else sys.stdin.read()
        toks = read_tokens(text)
        ok, at = recognise(g, 'File', toks)
        if not ok:
            print('not in the grammar: token %d of %d (%s)' % (at + 1, len(toks), toks[at] if at < len(toks) else 'end'))
            return 1
        return 0
    if cmd == 'gen':
        n = int(argv[2])
        seed = int(argv[3]) if len(argv) > 3 else 1
        for i in range(n):
            rnd = random.Random(seed + i)
            print('=== %d' % (seed + i))
            sys.stdout.write(render(generate(g, 'File', rnd, int(argv[4]) if len(argv) > 4 else 60), rnd))
        return 0
    if cmd in ('mutants', 'rejected'):
        want = cmd == 'mutants'
        n = int(argv[2])
        seed = int(argv[3]) if len(argv) > 3 else 1
        vocab = vocabulary(g)
        found, tries = 0, 0
        while found < n and tries < n * 200:
            tries += 1
            rnd = random.Random(seed * 100003 + tries)
            toks = to_tokens(generate(g, 'File', rnd, 30), rnd)
            if not toks:
                continue
            m = mutate(toks, vocab, rnd)
            if m == toks or recognise(g, 'File', m)[0] != want:
                continue
            found += 1
            print('=== %d' % tries)
            sys.stdout.write(render_tokens(m))
        return 0
    print(__doc__)
    return 2


if __name__ == '__main__':
    sys.exit(main(sys.argv))
