"""lrugen.py SEED N DIR: scripts for tests/corpus/lru.sh (their operations:
tests/corpus/lru/dump.gx) in DIR: the cases of the original's lru_test.go
whose keys are strings (the struct-key ones need struct map keys, which G
has not: LOG-lru.md), and N generated ones."""
import random
import sys


def original():
    """TestGet's string cases, TestRemove and TestEvict"""
    ops = []
    for key in ('myKey', 'nonsense'):
        ops += [('new', 0), ('add', 'myKey', 1234), ('get', key)]
    ops += [('new', 0), ('add', 'myKey', 1234), ('get', 'myKey'), ('remove', 'myKey'), ('get', 'myKey')]
    ops += [('new', 20), ('cb', 'on')] + [('add', 'myKey%d' % i, 1234) for i in range(22)] + [('len',)]
    return ops


def text(rng):
    n = rng.choice((0, 1, 1, 2, 5, 12, 40, 300, 5000))
    return ''.join(rng.choice('abcXYZ019 .,"\\$%{}\u00e9\u4e16') for _ in range(rng.randrange(n + 1)))


def generated(rng):
    keys = [''] + [text(rng) for _ in range(rng.choice((1, 3, 8, 30)))] + ['k%d' % i for i in range(rng.choice((0, 5, 40)))]
    key = lambda: rng.choice(keys)

    def new():
        return [('new', rng.choice((-1, 0, 0, 1, 2, 3, 5, 20)))] + ([('cb', 'on')] if rng.random() < 0.85 else [])
    ops = new()
    for _ in range(rng.choice((10, 60, 400))):
        what = rng.choices(('add', 'get', 'remove', 'oldest', 'len', 'clear', 'cb', 'new'),
                           (35, 30, 10, 6, 10, 2, 2, 1))[0]
        if what == 'add':
            ops.append(('add', key(), text(rng)))
        elif what in ('get', 'remove'):
            ops.append((what, key()))
        elif what == 'cb':
            ops.append(('cb', rng.choice(('on', 'off'))))
        elif what == 'new':
            ops += new()
        else:
            ops.append((what,))
    # what is left, in the list's order
    return ops + [('len',), ('cb', 'on')] + [('oldest',)] * 60 + [('len',)]


def write(path, ops):
    with open(path, 'w', encoding='utf-8') as f:
        for op in ops:
            f.write('\t'.join(map(str, op)) + '\n')


rng = random.Random(int(sys.argv[1]))
write(sys.argv[3] + '/original.script', original())
for i in range(int(sys.argv[2])):
    write('%s/g%04d.script' % (sys.argv[3], i), generated(rng))
