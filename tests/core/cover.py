"""What the core of docs/project/CORE.md cannot express (make core-cover).

  python3 -I tests/core/cover.py [-v] FILE.gx...   per program and per feature
  python3 -I tests/core/cover.py --check FILE.gx...  only: every construct is known

Reads `gxc -c FILE` (the typed tree, as s-expressions) and gives each function
the set of blockers: features it uses that the core does not model. What is not
a blocker is core, or surface (SURFACE below says how each lowers). A node or a
type the tables don't name is an error: new syntax can't pass as covered.
Nothing is lowered or checked, so "no blocker" is an upper bound
(tests/core/COVER.md). GXC names the compiler (./gxc).
"""
import collections
import os
import re
import subprocess
import sys

# blockers, with what the core would need
BLOCKERS = {
    'errors': 'an Error is a value with a kind and a message',
    'struct values': 'a struct holding references or strings, passed by value',
    'enum values': 'an enum holding references or strings, passed by value',
    'lists of values': 'a list whose elements are not pointers to structs',
    'slices and views': 'a second name for the elements of an array or list',
    'maps': 'an owner with keys', 'cells': 'an owner with one entry', 'slabs': 'an owner with handles',
    'channels': 'values passed between tasks', 'waits': 'when other tasks run',
    'interfaces': 'a context behind a method table', 'bound functions': 'a function value with a context',
    'interior pointers': 'the address of a field or element',
    'pointers to non-structs': 'a reference to something that is not a struct',
    'generics': 'instances are not in the typed tree: not classified',
    'C': 'the trusted base: needs a contract for each operation',
}
# what is not in CORE.md's syntax but needs no rule: how it lowers
SURFACE = {
    'scalars': 'numbers, bools, handles of C-free kinds: values with no reference (int)',
    'operators': 'arithmetic and comparison make ints; && and || are an if',
    'if, loops, break, continue': 'conditions and counts are not read (3.18)',
    'match, or, ?': 'a branch on a tag, and a load',
    'defer': 'its body written at each exit',
    'struct of scalars': 'a copy with no reference: an int',
    'list of scalars': 'an object in an arena without reference fields',
    'pointer to a scalar': 'a reference to a struct of one int',
    'print': 'reads its argument; what it formats is not kept',
    'string operations': 'concatenation, interpolation, string(b): a new string (fresh); a slice, trim: the same '
                         'reference; len, an index, a comparison: ints (3.19)',
}
SCALARS = {'void', 'bool', 'int', 'i8', 'i16', 'i32', 'i64', 'u8', 'u16', 'u32', 'u64', 'usize', 'f32', 'f64',
           'decimal', 'rune', 'byte', 'ErrorKind', 'none', '?'}
BINARY = {'+', '-', '*', '/', '%', '+%', '-%', '*%', '==', '!=', '<', '<=', '>', '>=', '&&', '||', '&', '|', '^',
          '<<', '>>', '&^'}
ASSIGN = {'=', '+=', '-=', '*=', '/=', '%=', '&=', '|=', '^=', '<<=', '>>=', '+%=', '-%=', '*%=', '&^='}
WAITS = {'sleep', 'yield', 'wait_read', 'wait_write', 'wait_read_for', 'wait_write_for'}
PRINTS = {'print', 'println', 'eprint', 'eprintln'}
PLAIN = {'block', 'nowait-block', 'if', 'if-expr', 'while', 'loop', 'for-in', 'for-each', 'return', 'break',
         'continue', 'match', 'arm', 'else', 'after', 'prop', 'some', 'defer', 'spawn', 'pool', 'taskgroup', '++', '--'}


LITERAL = re.compile(r'fn literal \(\d+:\d+\)')


class Unknown(Exception):
    pass


class Node:
    __slots__ = ('items', 'atom', 'type')

    def __init__(self, items=None, atom=None):
        self.items, self.atom, self.type = items, atom, None

    @property
    def head(self):
        return self.items[0].atom if self.items and self.items[0].atom is not None else None


class Reader:
    """the dump: ( ... ), "strings", 'c', atoms (brackets kept whole), each optionally :type"""

    def __init__(self, text):
        self.s, self.i = text, 0

    def space(self):
        while self.i < len(self.s) and self.s[self.i] in ' \n\t':
            self.i += 1

    def quoted(self, q):
        j = self.i + 1
        while self.s[j] != q:
            j += 2 if self.s[j] == '\\' else 1
        j += 1
        out, self.i = self.s[self.i:j], j
        return out

    def atom(self):
        m = LITERAL.match(self.s, self.i)  # a function literal's name: fn literal (16:10)
        if m:
            self.i = m.end()
            return m.group(0)
        j, depth = self.i, 0
        while j < len(self.s):
            c = self.s[j]
            if c == '[':
                depth += 1
            elif c == ']':
                depth -= 1
            elif depth == 0 and c in ' \n\t()':
                break
            elif depth == 0 and c == ':' and j > self.i:
                break
            j += 1
        out, self.i = self.s[self.i:j], j
        return out

    def node(self):
        self.space()
        c = self.s[self.i]
        if c == '(':
            self.i += 1
            items = []
            while True:
                self.space()
                if self.s[self.i] == ')':
                    self.i += 1
                    break
                items.append(self.node())
            n = Node(items=items)
        elif c in '"\'':
            n = Node(atom=self.quoted(c))
        elif self.s.startswith(':=', self.i):
            self.i += 2
            return Node(atom=':=')
        else:
            n = Node(atom=self.atom())
        if self.i < len(self.s) and self.s[self.i] == ':' and not self.s.startswith(':=', self.i):
            self.i += 1
            n.type = self.type()
        return n

    # ---- the type after ':', as gxc names it -> a tuple
    def type(self):
        s = self.s
        if s[self.i] == '(':  # a declared type inside brackets: cell[(? (& Leaf))]
            return declared(self.node())
        if s.startswith('read-only ', self.i):
            self.i += 10
        if s.startswith('nowait ', self.i):
            self.i += 7
        c = s[self.i]
        if c in '?!&':
            self.i += 1
            return (c, self.type())
        if s.startswith('[]', self.i):
            self.i += 2
            return ('[]', self.type())
        m = re.compile(r'fn( \((?:mut|into)\))?\(').match(s, self.i)
        if m:
            self.i = m.end()
            params = []
            while s[self.i] != ')':
                m2 = re.compile(r'(keep )?(mut |into )?').match(s, self.i)
                self.i = m2.end()
                params.append(self.type())
                if s.startswith(', ', self.i):
                    self.i += 2
            self.i += 1
            ret = ('name', 'void')
            # a result follows unless what follows is the next node (name:type, a literal or '(')
            r = re.compile(r' (read-only |[?!&]|\[\]|fn[ (]|[A-Za-z_][A-Za-z0-9_.]*(\[|(?![A-Za-z0-9_.:\[])))')
            if r.match(s, self.i):
                self.i += 1
                ret = self.type()
            return ('fn', m.group(1) is not None, tuple(params), ret)
        m = re.compile(r'[A-Za-z_][A-Za-z0-9_.]*').match(s, self.i)
        if not m:
            raise Unknown('type at %r' % s[self.i:self.i + 40])
        self.i = m.end()
        name = m.group(0)
        if self.i < len(s) and s[self.i] == '[':
            self.i += 1
            args = [self.type()]
            while s[self.i] in ', ':
                while s[self.i] in ', ':
                    self.i += 1
                args.append(self.type())
            if s[self.i] != ']':
                raise Unknown('type %r' % s[m.start():self.i + 20])
            self.i += 1
            if name == 'map':  # map[K]V
                return ('map', args[0], self.type())
            return (name, args[0])
        return ('name', name)


def declared(n):
    """a type written in a declaration, (& Nl), (map k v), cell[string] -> the tuple"""
    if n.atom is not None:
        r = Reader(n.atom)
        return r.type()
    h = n.head
    if h in ('&', '?', '!', '[]'):
        if h == '!' and n.items[1].atom == 'void':
            return ('!', ('name', 'void'))
        return (h, declared(n.items[1]))
    if h == 'map':
        return ('map', declared(n.items[1]), declared(n.items[2]))
    if h == 'chan':
        return ('chan', declared(n.items[1]))
    if h == 'fn-type':
        ps = []
        for p in n.items[1].items:
            while p.head == 'mut':
                p = p.items[1]
            ps.append(declared(p.items[1]) if p.items and p.head not in ('&', '?', '!', '[]', 'map', 'chan', 'fn-type') else declared(p))
        return ('fn', False, tuple(ps), declared(n.items[2]))
    raise Unknown('declared type (%s' % h)


def listed(t):
    while t is not None and t[0] in '?&':
        t = t[1]
    return t is not None and t[0] == 'list'


class Program:
    def __init__(self, tree):
        self.structs, self.enums, self.ifaces, self.ctypes, self.fns = {}, {}, set(), set(), []
        self.generic = set()  # generic structs
        if tree.head != 'root':
            raise Unknown('no (root')
        for d in tree.items[1:]:
            self.top(d)

    def top(self, d):
        words = [x.atom for x in d.items]
        k = 0
        while words[k] in ('pub', 'waits', 'noalloc', 'nowait', 'blocks'):
            k += 1
        h = words[k]
        rest = d.items[k + 1:]
        if h in ('fn', 'cfn'):
            recv = None
            if rest[0].atom is None:
                recv, rest = rest[0], rest[1:]
            name, rest = rest[0].atom, rest[1:]
            if name == 'test' and rest[0].atom is not None and rest[0].atom.startswith('"'):
                name, rest = name + ' ' + rest[0].atom, rest[1:]
            tparams = False
            if rest[0].atom is not None and rest[0].atom.startswith('['):
                tparams, rest = True, rest[1:]
            if h == 'cfn':
                self.ctypes.add(name)
                return
            params, ret, body = rest[0], rest[1], rest[2:]
            self.fns.append({'name': name, 'recv': recv, 'tparams': tparams or '[' in name, 'params': params.items,
                             'ret': ret, 'body': body})
        elif h == 'struct':
            name = rest[0].atom
            if name.startswith('C.'):
                return
            if any(f.atom is not None and f.atom.startswith('[') for f in rest[1:2]):
                self.generic.add(name)
            fields = [f for f in rest[1:] if f.atom is None]
            self.structs.setdefault(name, []).extend(fields)
        elif h == 'enum':
            self.enums.setdefault(rest[0].atom, []).extend(f for v in rest[1:] for f in v.items[1:])
            for v in rest[1:]:  # a match binds a variant's payload, typed Enum.Variant
                self.structs.setdefault('%s.%s' % (rest[0].atom, v.items[0].atom), []).extend(v.items[1:])
        elif h == 'interface':
            self.ifaces.add(rest[0].atom)
        elif h in ('type', 'ctype', 'struct C.'):
            self.ctypes.add(rest[0].atom)
        elif h in ('import', 'include', 'c', 'link', 'cconst', 'const', 'stdout', 'maphash', 'taskstack', 'signals'):
            pass
        else:
            raise Unknown('top-level (%s' % h)

    # ---- what a type needs
    def declared_name(self, name):
        """mod.Name, Name, Enum.Variant, mod.Enum.Variant -> the declaration's name"""
        parts = name.split('.')
        two = '.'.join(parts[-2:])
        return two if two in self.structs else parts[-1]

    def needs(self, t, out, seen=()):
        k = t[0]
        if k == 'name':
            name = t[1]
            base = self.declared_name(name)
            if name in SCALARS:
                return
            if name == 'string':
                return  # str (3.19)
            elif name in ('error', 'Error'):
                out.add('errors')
            elif name.startswith('C.'):
                out.add('C')
            elif base in self.generic:
                out.add('generics')
            elif base in self.ifaces:
                out.add('interfaces')
            elif base in self.structs or base in self.enums:
                fields = self.structs.get(base) or self.enums.get(base) or []
                if base not in seen and not all(self.flat(f, seen + (base,)) for f in fields):
                    out.add('struct values' if base in self.structs else 'enum values')
            elif re.fullmatch(r'[A-Z][0-9]?', name):
                out.add('generics')
            elif base in self.ctypes:
                out.add('C')
            else:
                raise Unknown('type %s' % name)
        elif k == '&':
            e = t[1]
            base = self.declared_name(e[1]) if e[0] == 'name' else None
            if base is not None and (base in self.structs or base in self.enums):
                return  # the core's reference
            if e[0] == 'name' and e[1].startswith('C.'):
                out.add('C')
                return
            if e[0] == 'name' and e[1] in SCALARS:
                return  # a pointer to a struct of one int
            out.add('pointers to non-structs')
            self.needs(e, out, seen)
        elif k == '?':
            self.needs(t[1], out, seen)
        elif k == '!':
            out.add('errors')
            self.needs(t[1], out, seen)
        elif k == '[]':
            out.add('slices and views')
            self.needs(t[1], out, seen)
        elif k == 'list':
            e = t[1]
            while e[0] == '?':
                e = e[1]
            sub = set()
            self.needs(e, sub, seen)
            if e[0] != '&' and (sub or e[0] != 'name'):
                out.add('lists of values')
            out |= sub
        elif k == 'map' and t[1] == ('name', 'int') and t[2] == ('name', 'string'):
            return  # an owner of strings (3.20), as the core's P_Str
        elif k == 'cell' and t[1] == ('name', 'string'):
            return  # a map with one slot (3.20)
        elif k == 'map':
            out.add('maps')
            self.needs(t[1], out, seen)
            self.needs(t[2], out, seen)
        elif k in ('cell', 'slab', 'id', 'chan'):
            out.add({'cell': 'cells', 'slab': 'slabs', 'id': 'slabs', 'chan': 'channels'}[k])
            self.needs(t[1], out, seen)
        elif k == 'fn':
            if t[1]:
                out.add('bound functions')
            for p in t[2]:
                self.needs(p, out, seen)
            self.needs(t[3], out, seen)
        elif self.declared_name(k) in self.generic:  # an instance: Set[string]
            out.add('generics')
        else:
            raise Unknown('type %r' % (t,))

    def flat(self, field, seen):
        """a field holding no reference and no string (an int to the core)"""
        t = declared(field.items[1])
        while t[0] == '?':
            t = t[1]
        if t[0] != 'name':
            return False
        base = self.declared_name(t[1])
        if t[1] in SCALARS:
            return True
        if base in self.structs or base in self.enums:
            return base in seen or all(self.flat(f, seen + (base,)) for f in self.structs.get(base) or self.enums[base])
        return False

    # ---- what a function's body needs
    def blockers(self, f):
        out = set()
        if f['tparams'] or (f['recv'] is not None and key(f).split('.')[0] in self.generic):
            return {'generics'}
        ps = list(f['params']) + ([f['recv']] if f['recv'] is not None else [])
        for p in ps:
            while p.head == 'mut' and p.items[1].atom is None:
                p = p.items[1]
            self.needs(declared(p.items[1]), out)
        self.needs(declared(f['ret']), out)
        for b in f['body']:
            self.walk(b, out)
        return out

    def walk(self, n, out, base=False):
        """base: n names a place the core has (a stack struct's field, &y, a literal made in place, a list's
        operation), so its type alone asks for nothing"""
        if base and n.head == '*' and len(n.items) == 2 and listed(n.items[1].type):
            self.walk(n.items[1], out, True)  # a list's operations are written on (* l)
            return
        if n.type is not None:
            if base:
                t = set()
                self.needs(n.type, t)
                out |= t - {'struct values', 'enum values'}
            else:
                self.needs(n.type, out)
        if n.atom is not None:
            a = n.atom
            if a.startswith('C.'):
                out.add('C')
            return
        if not n.items:
            return
        h, rest = n.head, n.items[1:]
        if h is None:
            raise Unknown('a list without a head')
        if h in PLAIN:
            if h == 'taskgroup' and rest and rest[0].head == 'opts':
                out.add('waits')
                rest = rest[0].items[1:] + rest[1:]
        elif h in ('let', 'or'):
            rest = [x for x in rest if x.atom is None or x.type is not None or x.atom[:1] in '"\'' ]
            if h == 'let':
                for x in rest:
                    self.walk(x, out, x.head == 'lit')  # y := S{..}: a stack struct
                return
        elif h == '&' and len(rest) == 1:
            if rest[0].head in ('.', 'index'):
                out.add('interior pointers')
            self.walk(rest[0], out, True)
            return
        elif h in BINARY or h in ASSIGN or h == '~' or h == '!':
            pass
        elif h in ('index', 'for-each'):
            for x in rest:
                self.walk(x, out, True)
            return
        elif h == '.':
            self.walk(rest[0], out, True)
            if rest[0].atom == 'C':
                out.add('C')
            return
        elif h == 'call':
            c = rest[0]
            if c.atom is None and c.head in ('chan', '[]', 'map', '?'):  # a type called: chan[i32](n)
                self.needs(declared(c), out)
                rest = rest[1:]
            if c.atom is not None:
                if c.atom.split(':')[0] in WAITS:
                    out.add('waits')
                if c.atom == 'bind':
                    out.add('bound functions')
                if c.atom in PRINTS:  # print reads its argument: nothing is made to keep
                    for x in rest[1:]:
                        parts = x.items[1:] if x.head == 'interp' else [x]
                        for y in parts:
                            if not (y.atom is not None and y.atom.startswith('"')):
                                self.walk(y.items[1] if y.head == 'fmt' else y, out)
                    return
        elif h in ('lit', 'finit'):
            rest = [x for x in rest[1:] if x.atom is None]
            for x in rest:
                for y in x.items[1:]:
                    self.walk(y, out)
            return
        elif h in ('list', 'array'):
            if rest and not (rest[0].atom == 'nil'):
                self.needs(declared(rest[0]), out)
            if h == 'array':
                out.add('slices and views')
            rest = rest[1:]
        elif h == 'map-lit':
            if rest[0].atom is not None:
                self.needs(Reader(rest[0].atom).type(), out)
            else:
                self.needs(declared(rest[0]), out)
            for pair in rest[1:]:
                for y in pair.items:
                    self.walk(y, out)
            return
        elif h == 'slice':
            if not (rest[0].type == ('name', 'string')):
                out.add('slices and views')
        elif h in ('interp', 'fmt'):
            pass
        elif h == 'select':
            out.add('channels')
        elif h == 'pcast':
            out.add('interfaces')
        elif h == 'c':
            out.add('C')
            return
        else:
            raise Unknown('(%s' % h)
        for x in rest:
            self.walk(x, out)

    def called(self, f):
        """the names a body mentions: an over-approximation of what it may call"""
        names = set()

        def go(n):
            if n.atom is not None:
                names.add(n.atom.split('[')[0])
                return
            for x in n.items:
                go(x)
        for b in f['body']:
            go(b)
        return names


def key(f):
    if f['recv'] is None:
        return f['name']
    p = f['recv']
    while p.head == 'mut' and p.items[1].atom is None:
        p = p.items[1]
    t = declared(p.items[1])
    while t[0] != 'name':
        t = t[1]
    return t[1].split('.')[-1] + '.' + f['name']


DECL = re.compile(r'^(?:pub )?(?:(?:nowait|noalloc) )*fn (?:\((?:mut )?\w+ (?:const )?&?([\w.]+)[^)]*\) )?(\w+)', re.M)
IMPORT = re.compile(r'^import (?:\w+ )?"([^"]+)"', re.M)


def own_keys(path):
    """the functions of the program's own files: the file and what it imports from its own directory"""
    home = os.path.dirname(os.path.abspath(path))
    todo, done, keys = [os.path.abspath(path)], set(), set()
    while todo:
        p = todo.pop()
        if p in done:
            continue
        done.add(p)
        with open(p, encoding='utf-8', errors='replace') as fh:
            text = fh.read()
        for recv, name in DECL.findall(text):
            keys.add(recv.split('.')[-1] + '.' + name if recv else name)
        for imp in IMPORT.findall(text):
            q = os.path.normpath(os.path.join(os.path.dirname(p), imp))
            if os.path.isfile(q) and os.path.dirname(q) == home:
                todo.append(q)
    return keys


def dump(path):
    gxc = os.environ.get('GXC', './gxc')
    r = subprocess.run([gxc, '-c', path], capture_output=True, text=True, errors='replace')
    if r.returncode != 0:
        r = subprocess.run([gxc, '-T', '-c', path], capture_output=True, text=True, errors='replace')
    if r.returncode != 0:
        sys.exit('cover: gxc -c %s: %s' % (path, r.stderr.strip()[:400]))
    return r.stdout


def program(path):
    """(own, library): key -> blockers, the library's only what main reaches"""
    try:
        p = Program(Reader(dump(path)).node())
    except Unknown as e:
        raise Unknown('%s: %s' % (path, e)) from None
    fns = {}
    for f in p.fns:
        fns.setdefault(key(f), []).append(f)
    mine = own_keys(path)
    byname = collections.defaultdict(list)
    for k, fs in fns.items():
        byname[k.split('.')[-1]].append(k)
    todo = [k for k in fns if k in mine]
    seen = set(todo)
    while todo:
        for f in fns[todo.pop()]:
            for name in p.called(f):
                for k in byname.get(name.split('.')[-1], ()):
                    if k not in seen:
                        seen.add(k)
                        todo.append(k)
    own, lib = {}, {}
    for k in sorted(seen):
        b = set()
        for f in fns[k]:
            try:
                b |= p.blockers(f)
            except Unknown as e:
                raise Unknown('%s: fn %s: %s' % (path, k, e)) from None
        (own if k in mine else lib)[k] = b
    return own, lib


def share(n, of):
    return '%d of %d (%d%%)' % (n, of, round(100 * n / of)) if of else '0 of 0'


def table(title, rows):
    """rows: the blockers of each function"""
    print('\n%s: %d functions, %s without a blocker' % (title, len(rows), share(sum(not b for b in rows), len(rows))))
    blocks = collections.Counter(x for b in rows for x in b)
    alone = collections.Counter(next(iter(b)) for b in rows if len(b) == 1)
    print('| blocker | functions it blocks | of those, alone |\n|---|---:|---:|')
    for name, n in sorted(blocks.items(), key=lambda kv: (-kv[1], kv[0])):
        print('| %s | %d | %d |' % (name, n, alone[name]))
    have, order = set(), []
    while True:  # each step the blocker that frees most functions, then the most blocked
        left = [b - have for b in rows if b - have]
        if not left:
            break
        count = collections.Counter(x for b in left for x in b)
        best = max(sorted(count), key=lambda x: (sum(b == {x} for b in left), count[x]))
        have.add(best)
        order.append('%s %d%%' % (best, round(100 * sum(not (b - have) for b in rows) / len(rows))))
    print('\nAdded one at a time (each the one that frees most), the share without a blocker:\n' + ', '.join(order))


def main(argv):
    check = '--check' in argv
    verbose = '-v' in argv
    paths = [a for a in argv if not a.startswith('-')]
    if not paths:
        sys.exit(__doc__.split('\n\n')[1])
    mine, libs, lines, bad = [], {}, [], []
    for path in paths:
        try:
            own, lib = program(path)
        except Unknown as e:
            bad.append(str(e))
            continue
        mine += own.values()
        libs.update({(k, frozenset(v)): v for k, v in lib.items()})
        free = [sum(not b for b in x.values()) for x in (own, lib)]
        lines.append('| %s | %s | %s |' % (path, share(free[0], len(own)), share(free[1], len(lib))))
        if verbose:
            for k, b in list(own.items()) + list(lib.items()):
                print('%s: %s: %s' % (path, k, ', '.join(sorted(b)) or '-'))
    if bad:
        print('\n'.join('cover: unknown: ' + b for b in bad), file=sys.stderr)
        return 1
    if check:
        print('cover: ok (%d programs, every construct classified)' % len(paths))
        return 0
    print('Functions without a blocker (an upper bound: classified, not lowered):\n')
    print('| program | its own functions | library functions it reaches |\n|---|---:|---:|')
    print('\n'.join(lines))
    table("The programs' own functions", mine)
    table('Library functions reached, each once', list(libs.values()))
    return 0


if __name__ == '__main__':
    sys.setrecursionlimit(20000)
    sys.exit(main(sys.argv[1:]))
