"""Emit a core program (tests/core/core.py) as G source, for gxc.

The mapping (CORE.md section 7 says where the two differ):
  every reference field is ?&T (G needs `none` to build an N, which holds an N); a local, a
  parameter and a result is &T; a load of a reference field that is used as a value or as a base
  is unwrapped, (e.f or { panic("nil") }), which is what the core does on a nil dereference;
  every local is `mut` (so passing it to a mut parameter is never a type error);
  new S{..} is &S{..}; a stack literal is `mut y := S{..}`; marks are the same words.
  A var is a `mut` local, `loop` is `for i in 0..3`, `if n` is `if flag(n)` (CORE.md 3.18).
A function value is the name `fn_g`; a function type is G's `fn(into &F) &F`; `let f T = g` at a type
wider than g's own is `f := widenK(fn_g)`, where widenK is the identity at T (G converts at a call).
Only the functions the program reaches are emitted and judged (gxc does not check the others).
The core struct M is a G enum with one variant V (E5, CORE.md 3.12), read by `match *p { V(h) { h.f } }`, and
a program that stores through it is skipped (an enum is never written).
A str is G's string: `"s"` a literal, `fresh()` an interpolation; reading one asks no `mut` (3.19).
Not emitted (Skip): lift of anything but a string (G's lift copies strings and slices, not pointers: deviation
6), and nil where G has no pointer that may be none (an argument, a let, a return).
"""
import core
from core import STRUCTS, isref


class Skip(Exception):
    pass


FUNCS = {}  # set by prep: the functions of the program, for roots

STR = ('ref', 'Str')  # a G string: a value, never written, so it asks nothing of what it was read from


def roots(e):
    """the variables an expression's value is read through (a read-only one makes it read-only);
    a call's result may be one of its arguments, or something reached from one"""
    t = e[0]
    if t == 'view':
        return {e[1]}
    if t == 'call':
        g = FUNCS.get(e[1])
        out = set()
        for a, (pn, pm, pt) in zip(e[2], g['params'] if g else []):
            if pt != 'int' and pt[0] == 'ref' and pt != STR and g['ret'] not in (None, 'Str') and ('keep' in pm or pt[1][:2] in ('L_', 'P_') or g['ret'] in core.reaches(pt[1]) or pt[1] in core.reaches(g['ret'])):
                out |= roots(a)
        return out
    if t in ('var', 'addr'):
        return {e[1]}
    if t == 'load':
        return roots(e[1])
    if t == 'lift':
        return roots(e[1])
    return set()


def used(body, names):
    """the function names a body calls or takes as values"""
    out = set()

    def ex(e):
        if e[0] in ('call', 'var') and e[1] in names:
            out.add(e[1])
        if e[0] == 'call':
            for a in e[2]:
                ex(a)
        elif e[0] in ('load', 'lift'):
            ex(e[1])
        elif e[0] == 'new':
            for f, x in e[2]:
                ex(x)

    def st(b):
        for s_ in b:
            if s_[0] in ('let', 'decl', 'set'):
                ex(s_[2])
            elif s_[0] == 'loop':
                st(s_[1])
            elif s_[0] == 'if':
                st(s_[2])
                st(s_[3])
            elif s_[0] == 'lets':
                for f, x in s_[3]:
                    ex(x)
            elif s_[0] == 'store':
                ex(s_[3])
            elif s_[0] in ('pool', 'group'):
                st(s_[1])
            elif s_[0] == 'for':
                st(s_[3])
            elif s_[0] in ('ret', 'expr', 'spawn', 'par'):
                ex(s_[1])
    st(body)
    return out


def reachable(prog):
    """gxc leaves out the functions the program never reaches, and does not check their bodies: the
    model must judge the same program"""
    keep, todo = set(), list(used(prog['main'], prog['funcs']))
    while todo:
        n = todo.pop()
        if n not in keep:
            keep.add(n)
            todo.extend(used(prog['funcs'][n]['body'], prog['funcs']))
    return {'funcs': {n: g for n, g in prog['funcs'].items() if n in keep}, 'main': prog['main']}


def prep(prog):
    """G has read-only pointers where the core has none: a pointer that is written through, handed to
    a mut parameter, or stored in a field must be mut (a parameter gets the mark; a local is declared
    mut). Returns the program with those parameters marked, and per function the locals that need it."""
    prog = reachable(prog)
    em = Emitter(prog)
    FUNCS.clear()
    FUNCS.update(prog['funcs'])
    funcs = {n: {'params': list(g['params']), 'ret': g['ret'], 'body': g['body']} for n, g in prog['funcs'].items()}
    units = dict(funcs)
    units['main'] = {'params': [], 'ret': None, 'body': prog['main']}
    need = {n: set() for n in units}
    changed = True
    while changed:
        changed = False
        for n, g in units.items():
            nd, defs = need[n], {}

            def mark(rs):
                nonlocal changed
                todo = list(rs)
                while todo:  # a name needs it, so do the names it was bound from (a chain of aliases)
                    r = todo.pop()
                    if r not in nd:
                        nd.add(r)
                        changed = True
                    for r2 in defs.get(r, ()):
                        if r2 not in nd:
                            todo.append(r2)

            def calls(e, env):
                if e[0] == 'call':
                    callee = funcs.get(e[1])
                    if callee:
                        pars = callee['params']
                    elif env.get(e[1]) and env[e[1]] != 'int' and env[e[1]][0] == 'fn':  # through a value: its type's marks
                        pars = [('p', pm, pt) for pm, pt in env[e[1]][1]]
                    else:
                        pars = []
                    for a, par in zip(e[2], pars):
                        calls(a, env)
                        if 'mut' in par[1] or 'into' in par[1]:
                            mark(roots(a))
                    if not pars:
                        for a in e[2]:
                            calls(a, env)
                elif e[0] == 'load' or e[0] == 'lift':
                    calls(e[1], env)
                elif e[0] == 'new':
                    for f, x in e[2]:
                        calls(x, env)
                        if STRUCTS[e[1]][f] not in ('int', STR):
                            mark(roots(x))

            def isref_expr(e, env):
                try:
                    ty = em.ety(e, env)
                except Skip:
                    return False
                return ty != 'int' and ty != STR and ty[0] in ('ref', 'field', 'stack')

            def isstr(e, env):
                try:
                    return em.ety(e, env) == STR
                except Skip:
                    return False

            def walk(body, env):
                env = dict(env)
                for st in body:
                    t = st[0]
                    if t == 'let':
                        calls(st[2], env)
                        defs[st[1]] = set() if isstr(st[2], env) else roots(st[2])
                        try:
                            ty = em.ety(st[2], env)
                            if ty != 'int' and ty[0] == 'fnname':
                                ty = core.fn_type(funcs[ty[1]])
                            if len(st) > 3:
                                ty = st[3]
                            env[st[1]] = ('ref', ty[1]) if ty != 'int' and ty[0] == 'field' else ty
                        except Skip:
                            pass
                    elif t in ('decl', 'set'):  # a var is `mut`: what it is given must be writable (E1109)
                        calls(st[2], env)
                        rs = set() if isstr(st[2], env) else roots(st[2])
                        defs[st[1]] = defs.get(st[1], set()) | rs
                        mark({st[1]})
                        mark(rs)
                        if t == 'decl':
                            try:
                                ty = em.ety(st[2], env)
                                env[st[1]] = ('ref', ty[1]) if ty != 'int' and ty[0] == 'field' else ty
                            except Skip:
                                pass
                    elif t == 'loop':
                        walk(st[1], env)
                    elif t == 'if':
                        walk(st[2], env)
                        walk(st[3], env)
                    elif t == 'lets':
                        for f, x in st[3]:
                            calls(x, env)
                            if STRUCTS[st[2]][f] not in ('int', STR):
                                mark(roots(x))
                        env[st[1]] = ('stack', st[2])
                    elif t == 'del':
                        mark({st[1]})
                    elif t == 'store':
                        calls(st[3], env)
                        mark({st[1]})
                        if isref_expr(st[3], env):
                            mark(roots(st[3]))
                    elif t in ('pool', 'group'):
                        walk(st[1], env)
                    elif t == 'for':  # p is c's element: as let p = c.e
                        defs[st[1]] = {st[2]}
                        ev_ = dict(env)
                        ev_[st[1]] = ('ref', STRUCTS[env[st[2]][1]]['e'][1]) if st[2] in env else None
                        walk(st[3], ev_)
                    elif t in ('ret', 'expr', 'spawn', 'par'):
                        calls(st[1], env)
                        if t == 'ret' and st[1][0] == 'load' and not isstr(st[1], env):
                            mark(roots(st[1]))  # &T is writable: what is read from a read-only one is not
            walk(g['body'], {pn: pt for pn, pm, pt in g['params'] if pt != 'int'})
        for n, g in funcs.items():  # a parameter that needs it gets the mark
            ps = []
            for pn, pm, pt in g['params']:
                if pn in need[n] and pt != 'int' and pt != STR and pt[0] == 'ref' and 'mut' not in pm:
                    pm = frozenset(pm | {'mut'})
                    changed = True
                ps.append((pn, pm, pt))
            g['params'] = ps
    return {'funcs': funcs, 'main': prog['main']}, need


GOPS = {'int': 'int'}


ENUMS = {'M'}  # the core structs that G gets as an enum with one variant V (E5): built, read by match, never written


def structs():
    out = []
    for n, fs in STRUCTS.items():
        if n == 'Str':  # G's own string
            continue
        if n in ENUMS:
            out.append('enum %s {\n\tV {\n%s\n\t}\n}' % (n, '\n'.join('\t\t%s %s' % (f, 'int' if t == 'int' else '?&' + t[1]) for f, t in fs.items())))
            continue
        lines = ['struct %s {' % n]
        for f, t in fs.items():
            lines.append('\t%s %s' % (f, 'int' if t == 'int' else 'string' if t == STR else '?&' + t[1]))
        lines.append('}')
        out.append('\n'.join(lines))
    return '\n\n'.join(out)


def gtype(pt):
    if pt == 'int':
        return 'int'
    if pt == STR:
        return 'string'
    if pt[0] == 'ref' and pt[1][:2] == 'L_':
        return 'list[%s]' % ('string' if pt[1] == 'L_Str' else '?&' + pt[1][2:])
    if pt[0] == 'ref' and pt[1][:2] == 'P_':
        return 'map[int]%s' % ('string' if pt[1] == 'P_Str' else '?&' + pt[1][2:])
    if pt[0] == 'fn':
        ps = ', '.join(marks(m) + gtype(t) for m, t in pt[1])
        return 'fn(%s)%s' % (ps, ' ' + gtype(('ref', pt[2])) if pt[2] else '')
    return '&' + pt[1]


def marks(m):
    order = []
    if 'keep' in m:
        order.append('keep')
    if 'into' in m:
        order.append('into')
    elif 'mut' in m:
        order.append('mut')
    return ''.join(x + ' ' for x in order)


class Emitter:
    def __init__(self, prog, need=None):
        self.prog = prog
        self.funcs = prog['funcs']
        self.need, self.cur = need or {}, None
        self.widen = {}
        self.nkey = 0
        self.nloop, self.flag = 0, False
        self.pars, self.npar = {}, 0

    # types of expressions: 'int' | ('ref', S) | ('field', S) (an unwrapped-on-demand ref field) | ('nil',)
    def ety(self, e, env):
        t = e[0]
        if t == 'int':
            return 'int'
        if t == 'nil':
            return ('nil',)
        if t == 'view':
            return env[e[1]]
        if t in ('var', 'addr'):
            ty = env.get(e[1])
            if ty is None:
                if t == 'var' and e[1] in self.funcs:
                    return ('fnname', e[1])
                raise Skip('unbound %s' % e[1])
            if t == 'addr':
                return ('ref', ty[1])
            return ty
        if t == 'load':
            b = self.ety(e[1], env)
            if b == 'int' or b[0] not in ('ref', 'stack', 'field'):
                raise Skip('load base')
            ft = STRUCTS[b[1]][e[2]]
            return ft if ft in ('int', STR) else ('field', ft[1])
        if t == 'new':
            return ('ref', e[1])
        if t in ('lit', 'fresh'):
            return STR
        if t == 'lift':
            if self.ety(e[1], env) == STR:
                return STR
            raise Skip('lift')
        if t == 'call':
            g = self.funcs.get(e[1])
            if g is not None:
                ret = g['ret']
            else:
                ft = env.get(e[1])
                if ft is None or ft[0] != 'fn':
                    raise Skip('call %s' % e[1])
                ret = ft[2]
            return ('ref', ret) if ret else 'void'
        raise Skip(str(e))

    def val(self, e, env, opt=False):
        """e as a value: of type &T (opt False) or ?&T (opt True, a field's)"""
        t = e[0]
        if t == 'nil':
            if not opt:
                raise Skip('nil where G has no none')
            return 'none'
        if t == 'int':
            return str(e[1])
        if t == 'var':
            if e[1] not in env and e[1] in self.funcs:
                return 'fn_' + e[1]
            return e[1]
        if t == 'addr':
            return '&' + e[1]
        if t == 'load':
            s = self.access(e, env)
            ty = self.ety(e, env)
            if ty not in ('int', STR) and not opt:
                return '(%s or { panic("nil") })' % s
            return s
        if t == 'lit':
            return '"lit"'
        if t == 'fresh':
            return '"f${1}"'  # an interpolation allocates in the current arena
        if t == 'lift':
            if self.ety(e[1], env) == STR:
                return 'lift(%s)' % self.val(e[1], env)
            raise Skip('lift')
        if t == 'new':
            if e[1][:2] in ('L_', 'P_'):  # a collection of one element, which may be none
                x = self.val(e[2][0][1], env, opt=True)
                el = 'string' if e[1][2:] == 'Str' else '?&' + e[1][2:]
                return 'list[%s]{%s}' % (el, x) if e[1][0] == 'L' else 'map[int]%s{0: %s}' % (el, x)
            return '&' + self.lit(e[1], e[2], env)
        if t == 'call':
            return self.call(e, env)
        raise Skip(str(e))

    def base(self, e, env):
        """e as something a field is read or written through"""
        ty = self.ety(e, env)
        if ty == 'int' or ty[0] in ('nil', 'fnname', 'fn'):
            raise Skip('base')
        if e[0] == 'load':
            return '(%s or { panic("nil") })' % self.access(e, env)
        return self.val(e, env)

    def access(self, e, env):
        s = self.sname(e[1], env)
        if s in ENUMS:  # an enum's payload is read by a match, through the pointer or on the value
            bt = self.ety(e[1], env)
            return '(match %s%s { V(h) { h.%s } })' % ('' if bt[0] == 'stack' else '*', self.base(e[1], env), e[2])
        return self.fld(self.base(e[1], env), s, e[2])

    def sname(self, e, env):
        """the struct an expression points to"""
        ty = self.ety(e, env)
        return ty[1] if ty != 'int' and ty[0] in ('ref', 'stack', 'field') else None

    def fld(self, lhs, s, f):
        """field f of what lhs holds, of struct s: for a collection, element i (e is 0, e3 is 3)"""
        if s and s[:2] in ('L_', 'P_'):
            return '%s[%s]' % (lhs, 0 if f == 'e' else f[1:])
        return '%s.%s' % (lhs, f)

    def lit(self, s, fields, env):
        parts = []
        sn = s
        if s in ENUMS:
            s = s + '.V'
        for f, x in fields:
            ft = STRUCTS[sn][f]
            parts.append('%s: %s' % (f, self.val(x, env, opt=(ft != 'int'))))
        return '%s{%s}' % (s, ', '.join(parts))

    def call(self, e, env):
        args = []
        g = self.funcs.get(e[1])
        for a in e[2]:
            if a[0] == 'nil':
                raise Skip('nil argument')
            args.append(self.val(a, env))
        return '%s(%s)' % (('fn_' + e[1]) if g is not None else e[1], ', '.join(args))

    def widen_name(self, t):
        return self.widen.setdefault(t, 'widen%d' % len(self.widen))

    def m(self, x):
        return 'mut ' if x in self.need.get(self.cur, ()) else ''

    def stmts(self, body, env, ind):
        env = dict(env)
        out = []
        p = '\t' * ind
        for s in body:
            t = s[0]
            if t == 'let' and s[2][0] == 'view':  # a view of the list's storage: its slice, l[..]
                out.append('%s%s%s := %s[..]' % (p, self.m(s[1]), s[1], s[2][1]))
                env[s[1]] = env[s[2][1]]
                continue
            if t == 'let':
                ty = self.ety(s[2], env)
                if ty == 'void' or ty == ('nil',):
                    raise Skip('let of void or nil')
                if ty[0] == 'field':
                    ty = ('ref', ty[1])
                if ty[0] == 'fnname':  # let f T = g: G has no annotation; a wider T is a call of widen(g)
                    own = core.fn_type(self.funcs[ty[1]])
                    ann = s[3] if len(s) > 3 else own
                    val = 'fn_' + ty[1] if ann == own else '%s(fn_%s)' % (self.widen_name(ann), ty[1])
                    out.append('%s%s := %s' % (p, s[1], val))
                    env[s[1]] = ann
                    continue
                if ty[0] == 'fn':
                    out.append('%s%s := %s' % (p, s[1], self.val(s[2], env)))
                    env[s[1]] = ty
                    continue
                out.append('%s%s%s := %s' % (p, self.m(s[1]), s[1], self.val(s[2], env)))
                env[s[1]] = ty
            elif t == 'decl':  # var x = e
                ty = self.ety(s[2], env)
                if ty == 'int' or ty == 'void' or ty[0] not in ('ref', 'field'):
                    raise Skip('var of what is not a reference')
                out.append('%smut %s := %s' % (p, s[1], self.val(s[2], env)))
                env[s[1]] = ('ref', ty[1])
            elif t == 'set':
                if s[1] not in env:
                    raise Skip('assignment to an unbound name')
                out.append('%s%s = %s' % (p, s[1], self.val(s[2], env)))
            elif t == 'loop':
                self.nloop += 1
                out.append('%sfor i%d_ in 0..%d {' % (p, self.nloop, core.LOOPS))
                out.extend(self.stmts(s[1], env, ind + 1))
                out.append(p + '}')
            elif t == 'if':  # the condition is a literal the checkers must not read: through a call
                self.flag = True
                out.append('%sif flag(%d) {' % (p, s[1]))
                out.extend(self.stmts(s[2], env, ind + 1))
                if s[3]:
                    out.append(p + '} else {')
                    out.extend(self.stmts(s[3], env, ind + 1))
                out.append(p + '}')
            elif t == 'lets':
                out.append('%s%s%s := %s' % (p, self.m(s[1]), s[1], self.lit(s[2], s[3], env)))
                env[s[1]] = ('stack', s[2])
            elif t == 'store':
                root = env.get(s[1])
                if root is None:
                    raise Skip('store root')
                cur, lhs = root[1], s[1]
                t_, bad = cur, cur in ENUMS
                for f in s[2][:-1]:
                    t_ = STRUCTS[t_][f][1]
                    bad = bad or t_ in ENUMS
                if bad:
                    raise Skip('enum store')
                for f in s[2][:-1]:
                    lhs = '(%s or { panic("nil") })' % self.fld(lhs, cur, f)
                    cur = STRUCTS[cur][f][1]
                last = s[2][-1]
                ft = STRUCTS[cur][last]
                v = self.val(s[3], env, opt=(ft != 'int'))
                if last == 'e+':  # c.add(v): a list pushes, a map takes a new key
                    self.nkey += 1
                    out.append('%s%s.push(%s)' % (p, lhs, v) if cur[0] == 'L' else '%s%s[%d] = %s' % (p, lhs, 100 + self.nkey, v))
                else:
                    out.append('%s%s = %s' % (p, self.fld(lhs, cur, last), v))
            elif t == 'del':  # c.del(i): remove the entry (an owner is a map)
                if env.get(s[1]) is None:
                    raise Skip('del root')
                out.append('%s%s.remove(%d)' % (p, s[1], 0 if s[2] == 'e' else int(s[2][1:])))
            elif t == 'for':  # for p in c: G binds the element (an option) and then the pointer
                c = env.get(s[2])
                if c is None or c == 'int' or c[1][:2] not in ('L_', 'P_'):
                    raise Skip('for')
                n = len(env)
                env2 = dict(env)
                env2[s[1]] = ('ref', STRUCTS[c[1]]['e'][1])
                mut = s[1] in self.need.get(self.cur, ())
                if mut and c[1][0] == 'P':
                    raise Skip('write through a map element')  # (G: for mut loops over a slice's or a list's elements)
                head = ("for mut x%d in %s {" if mut else "for x%d in %s {") % (n, s[2]) if c[1][0] == 'L' else 'for k%d, x%d in %s {' % (n, n, s[2])
                out.append(p + head)
                out.append('%s\tif %s := x%d {' % (p, s[1], n))
                out.extend(self.stmts(s[3], env2, ind + 2))
                out.append(p + '\t}')
                out.append(p + '}')
            elif t in ('pool', 'group'):
                out.append(p + ('pool {' if t == 'pool' else 'taskgroup {'))
                out.extend(self.stmts(s[1], env, ind + 1))
                out.append(p + '}')
            elif t == 'spawn':
                out.append(p + 'spawn ' + self.val(s[1], env))
            elif t == 'par':  # parallel g(a): two workers, work bound to a (SPEC 12); a wrapper gives g the shape of work
                call = s[1]
                self.pars[call[1]] = self.funcs[call[1]]['params'][0]
                self.npar += 1
                out.append('%sr%d := parallel(2, bind(work_%s, %s))' % (p, self.npar, call[1], self.val(call[2][0], env)))
            elif t == 'ret':
                out.append('%sreturn %s' % (p, self.val(s[1], env)))
            elif t == 'expr':
                if s[1][0] != 'call':
                    raise Skip('expression statement')
                # a part of a variable given as an argument is bound by `if t := x.f` first: gxc follows that name to the
                # part (path_of), and does not follow an `or` that unwraps it
                call, binds, env2 = s[1], [], dict(env)
                args = []
                for a_ in call[2]:
                    ty_ = self.ety(a_, env) if a_[0] != 'nil' else None
                    if a_[0] == 'load' and ty_ != 'int' and ty_[0] == 'field':
                        nm = 't%d' % (len(env2) + len(binds))
                        binds.append((nm, self.access(a_, env)))
                        env2[nm] = ('ref', ty_[1])
                        args.append(('var', nm))
                    else:
                        args.append(a_)
                ind2 = p
                for nm, acc in binds:
                    out.append('%sif %s := %s {' % (ind2, nm, acc))
                    ind2 += '\t'
                out.append(ind2 + self.val(('call', call[1], args), env2))
                for _ in binds:
                    ind2 = ind2[:-1]
                    out.append(ind2 + '}')
            else:
                raise Skip(str(s))
        return out

    def program(self):
        out = [structs()]
        for n, g in self.funcs.items():
            self.cur = n
            env = {}
            ps = []
            for pn, pm, pt in g['params']:
                ps.append('%s%s %s' % (marks(pm), pn, gtype(pt)))
                env[pn] = pt
            head = 'fn fn_%s(%s)%s {' % (n, ', '.join(ps), ' ' + gtype(('ref', g['ret'])) if g['ret'] else '')
            body = self.stmts(g['body'], env, 1)
            if g['ret'] and not (g['body'] and g['body'][-1][0] == 'ret'):  # the core may fall off the end; G ends in a return
                body.append('\tpanic("no return")')
            out.append('\n'.join([head] + body + ['}']))
        self.cur = 'main'
        main = self.stmts(self.prog['main'], {}, 1)
        for g_, (pn_, pm_, pt_) in self.pars.items():  # work(p, i, n) calls g(p), and returns 0
            out.append('fn work_%s(%sp0 %s, i int, n int) int {\n\tfn_%s(p0)\n\treturn 0\n}' % (g_, marks(pm_), gtype(pt_), g_))
        for t, n in self.widen.items():  # the identity at a wider type: where G converts a function value
            out.append('fn %s(f %s) %s {\n\treturn f\n}' % (n, gtype(t), gtype(t)))
        if self.flag:
            out.append('fn flag(n int) bool {\n\treturn n != 0\n}')
        out.append('\n'.join(['fn main() {'] + main + ['}']))
        return '\n\n'.join(out) + '\n'


def emit(prog):
    """-> (the program as the model must judge it, with the marks G needs added; its G source)"""
    prog2, need = prep(prog)
    return prog2, Emitter(prog2, need).program()
