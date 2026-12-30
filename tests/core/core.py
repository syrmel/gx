#!/usr/bin/env python3
"""An executable model of docs/project/CORE.md (lambda-pool).

Written from CORE.md, not from src/escape.c, so that it is an independent
oracle: a checker (sections 3.x), an interpreter with arenas and slots that
raises Fault on a dead home (section 2), and a seeded generator of programs.

  core.py fuzz [--n N] [--from SEED] [--mutate RULE] [--show] [--cov]
  core.py enum [--arity N] [--b1 N] [--b2 N] [--pool-len N] [--per-sig N] [--frac F]
               [--mutate RULE] [--cov] [--kill-table] [--jobs N]   bounded exhaustive search,
               split over N processes (JOBS, else the processors, at most 8)
  core.py mutations            list the rules --mutate can switch off
  core.py cases [DIR]          run the programs of tests/core/cases

fuzz: every program the checker accepts is run; a Fault is a counterexample
to the theorem (or to this file). With --mutate RULE the checker has one
rule switched off, and a Fault is expected: no Fault means the rule is
not needed for the programs the generator makes.
Exit status: 1 on a Fault without --mutate, or none with it.
"""
import os
import random
import sys

# ---------------------------------------------------------------- structs
import re


class Coll(dict):
    """A collection of pointers (E4, CORE.md 3.11) as a struct with one abstract field `e`, its elements:
    the field named e is element 0, e3 is element 3, and e+ (a store only) appends. L_S is list[&S], P_S is
    map[int]&S (the same to the calculus, written differently in G)."""
    def __init__(self, elem):
        super().__init__({'e': ('ref', elem)})
        self.elem = elem

    def __getitem__(self, k):
        return super().__getitem__('e' if re.fullmatch(r'e\+|e\d*', k) else k)

    def get(self, k, d=None):
        return super().get('e' if re.fullmatch(r'e\+|e\d*', k) else k, d)


class Structs(dict):
    def __missing__(self, k):
        if k[:2] in ('L_', 'P_') and k[2:] in self:
            return Coll(k[2:])
        raise KeyError(k)


STRUCTS = Structs({  # name -> {field: 'int' | ('ref', S)}
    'Leaf': {'x': 'int'},
    'F': {'l': ('ref', 'Leaf'), 'x': 'int'},
    'N': {'g': ('ref', 'N'), 'l': ('ref', 'Leaf'), 'x': 'int'},
    'M': {'n': ('ref', 'N'), 'x': 'int'},  # holds an N, which no N can hold: results made from an N argument
    'Str': {},  # a string (CORE.md 3.19), written `str`: a reference to bytes that are never written
    'T': {'s': ('ref', 'Str'), 'x': 'int'},  # holds a string
})
COLLS = ['L_N', 'P_N', 'L_Leaf']  # the collections the enumerator makes
OWNER = 'P_Str'  # an owner (3.20): a map of strings, which copies what is stored in it and frees what it replaces
BASE = ['Leaf', 'F', 'N', 'M']  # the structs of every phase of the search but the strings'
STRS = ['Str', 'T']  # what the strings' phase is made of
OWNS = ['Str', OWNER, 'L_Str']  # the owners' phase: a string, an owner of strings, and a list of strings (which is not one)
ALLCOLLS = COLLS + [OWNER, 'L_Str']


def fits(ty, s):
    """a value of reference type ty where a reference to an s is wanted: nil fits any struct, and no string"""
    return ty[1] == s or (ty[1] is None and s != 'Str')


def isref(pt):
    """a reference type (not int, not a function type)"""
    return pt != 'int' and pt[0] == 'ref'


def fn_type(g):
    """the type of the function value g: its own marks, exactly"""
    return ('fn', tuple((pm, pt) for _, pm, pt in g['params']), g['ret'])


def converts(src, dst):
    """a value of function type src may be taken as dst: the same types, and no mark that dst lacks
    (what it does is no more than the type allows the caller to assume)"""
    if src[0] != 'fn' or dst[0] != 'fn' or len(src[1]) != len(dst[1]) or src[2] != dst[2]:
        return False
    return all(p1 == p2 and m1 <= m2 for (m1, p1), (m2, p2) in zip(src[1], dst[1]))


def step(f):
    """a field step of a path: a collection's elements are all []"""
    return '[]' if re.fullmatch(r'e\+|e\d*', f) else '.' + f


def overlap(a, b):
    """do two paths (root, path) name overlapping parts: the same variable and one a prefix of the other"""
    if a is None or b is None or a[0] != b[0]:
        return False
    x, y = (a[1], b[1]) if len(a[1]) <= len(b[1]) else (b[1], a[1])
    return y.startswith(x) and (len(x) == len(y) or y[len(x)] in '.[')


def mentions(x, name):
    """does a statement or an expression use the variable name (as a value, a store's root, a loop's collection)"""
    if isinstance(x, tuple):
        if x == ('var', name) or (x and x[0] in ('store', 'del') and len(x) > 1 and x[1] == name) or \
                (x and x[0] == 'for' and len(x) > 3 and x[2] == name):
            return True
        return any(mentions(y, name) for y in x)
    if isinstance(x, list):
        return any(mentions(y, name) for y in x)
    return False


def within(a, b):
    """is path a (root, path) a prefix of path b, or the same: a is the whole of which b is a part"""
    if a is None or b is None or a[0] != b[0]:
        return False
    return b[1].startswith(a[1]) and (len(a[1]) == len(b[1]) or b[1][len(a[1])] in '.[')


def is_leaf(s):
    """a place that takes no pointer: only ints, or (an owner, 3.20) strings, which it copies"""
    return s == OWNER or all(t == 'int' for t in STRUCTS[s].values())


def is_flat(s):
    return all(t == 'int' or is_leaf(t[1]) for t in STRUCTS[s].values())


def reaches(s):
    """the struct types an object of type s can hold, through reference fields, itself included"""
    seen, st = set(), [s]
    while st:
        x = st.pop()
        if x in seen:
            continue
        seen.add(x)
        st.extend(t for _, t in ref_fields(x))
    return seen


def ref_fields(s):
    return [(f, t[1]) for f, t in STRUCTS[s].items() if t != 'int']


MUTATIONS = {
    'numeric': 'numeric branch accepts any rank (J not compared)',
    'odd': 'numeric branch accepts a slot address (odd rank)',
    'unknown0': 'an unknown place is taken as infinitely old (no U)',
    'passup-mut': 'pass up without mut on the places',
    'passup-into': 'pass up without into for a value made here',
    'passup-keep': 'pass up without keep on the value sources',
    'call-into': 'the call rule has no into line',
    'call-keep': 'the call rule has no keep line',
    'flat': 'every parameter is taken as flat',
    'lift-nocopy': 'lift does not copy (the interpreter shares the object)',
    'return': 'return accepts any rank',
    'sources': 'a call result has no sources from its arguments',
    'made': 'every call result is taken as made here (its own memory in the current arena)',
    'made-src': 'made_call ignores whether a parameter\'s type could hold the result\'s',
    'made-args': 'a made call\'s result is not older even with reference arguments',
    'clean': 'every local made by new in a pool is clean (the older marks are ignored)',
    'clean-keep': 'a call that stores another argument through a local does not make it older',
    'clean-store': 'a store or binding of an older value does not make the local older',
    'new-src': 'a literal made by new forgets the parameters its fields came from',
    'k-view': 'a view of a list may be used after a change of the list\'s length (E2002)',
    'k-loop': 'a loop over a collection may change its length in its body (E2008, E2009)',
    'k-args': 'two arguments of a call may overlap where the callee may change one (E2007)',
    'readonly': 'a store of nil through a parameter without mut is accepted (read-only is lost)',
    'passmut': 'a parameter without mut may be given to a mut parameter (read-only is lost)',
    'par': 'a parallel worker may write through what it shares (rule 10)',
    'task13': 'a task may be given a value made in a pool inside its taskgroup (rule 13)',
    'task-into': 'a task is checked as a call made in the current pool, not one placed at its taskgroup',
    'conv': 'a function value is taken as any type of the same shape (marks not compared)',
    'valmarks': 'a call through a function value is checked as if the type had no marks',
    'no-known': 'a call through a local bound to g uses the marks of its type, not g\'s',
    'call-fresh': 'a literal written as an argument is taken as made here, whatever the call stores into it',
    'new-keep': 'a literal may hold a parameter that is not keep (it may be the address of a slot)',
    'arg-keep': 'a keep argument is checked only against the places the callee stores through, not on its own',
    'var-flow': 'a var has only the facts of the assignments before it in the text (no fixpoint over the function)',
    'var-sources': 'an assignment to a var adds no sources: it keeps those it was declared with',
    'var-rank': 'a var may be assigned a value younger than the block it was declared in (or a slot address)',
    'var-clean': 'a var made by new in a pool is clean, whatever is assigned to it later',
    'join': 'a call result takes the plain max of its arguments\' ranks (a slot address can look like an arena object)',
    'str-nocopy-return': 'a string returned from inside a pool is not copied (the interpreter hands out the pool\'s)',
    'str-nocopy-lift': 'lift does not copy a string (the interpreter shares it)',
    'owner-nocopy-store': 'an owner keeps the string it is given, not a copy of it',
    'owner-nocopy-read': 'a read of an owner\'s element hands out the owner\'s copy',
    'owner-nopin': 'an owner frees a copy at once, though a name reads it in place',
    'owner-pin-nocopy': 'a use of a name for an owner\'s entry hands out the owner\'s copy',
}


# mutations the core needs that the bounded search shows at neither size: a hand-written case does (the case check
# asks for it, the kill table expects them to survive)
CASE_ONLY = {
    'join': 'c14 (once taken for killed at arity 2: the unmutated model faulted too)',
    'new-keep': 'c54: needs a callee that returns an object holding a parameter, a load and a store, three statements',
    'arg-keep': 'c55: the same through a second function',
    'owner-nocopy-read': 'c73: a read held in a local through a call, the owner replacing the element, a use: three statements, '
                         'where the bounded search has two',
    'odd': 'c56: three nested pools; since keep arguments are checked on their own, no shorter way is left',
}

# mutations the core does not need, and why (the case check and the kill table expect them to survive)
REDUNDANT = {
    'no-known': 'only precision: g\'s marks are a subset of its type\'s, so a call checked against the type is refused '
                'wherever one checked against g is (case c24 is refused under it, and accepted without)',
    'new-src': 'needs a body of three statements (new from a parameter, a load, a store through it: case c26); the '
               'standing bound is two, and --b1 3 with --per-sig 1 keeps the richest body of a signature, not that one',
    'made-src': 'made_call asks that no parameter\'s type can hold the result\'s. In the core a call with no '
                'reference argument has no reference parameter, so it holds trivially where it matters for '
                '"not older", and for lo (the result\'s own memory) it is not needed at all',
}


class Refuse(Exception):
    pass


class IllTyped(Exception):
    pass


# ---------------------------------------------------------------- checker
class Info:
    def __init__(self, ty, r, S, lo, b=None, clean=False, known=None, path=None):
        self.ty, self.r, self.S, self.lo, self.b, self.clean, self.known = ty, r, S, lo, b, clean, known
        self.path = path  # the part of a variable this name stands for (root, 'path'), for K
        self.viewof = None  # the path of the list this name is a view of
        self.var = None  # a `var` (3.18): (its declaration, the arena depth it was declared at)
        self.named = False  # a name for an owner's entry (3.20): read in place, each use a copy


def join(a, b):
    """The rank of a value that may be either: the younger, and odd (a slot's address) if either is."""
    if a == -1:
        return b
    if b == -1:
        return a
    m = max(a, b)
    return m if (a % 2 == b % 2 or m % 2 == 1) else m + 1


def down(r):
    return r if (r % 2 == 0 or r == -1) else r - 1


import collections

COV_ACC = collections.Counter()  # branches hit by programs the checker accepted
COV_REF = collections.Counter()  # ... by programs it refused (up to the refusal)
BRANCHES = [
    'judge:nil', 'judge:numeric-ok', 'judge:numeric-S', 'judge:numeric-odd', 'judge:numeric-rank',
    'judge:passup-ok', 'judge:passup-rank', 'judge:passup-mut',
    'judge:passup-into', 'judge:passup-keep', 'judge:passup-r0', 'judge:passup-S',
    'call:into-line', 'call:keep-line', 'call:mut-line', 'store:readonly', 'call:flat', 'call:nonflat', 'call:clean', 'made:fn', 'made:call',
    'call:value', 'call:known', 'conv:ok', 'conv:refuse', 'spawn', 'task:ok13', 'task:refuse13', 'par', 'par:refuse', 'k:args-refuse', 'k:loop-refuse',
    'new:keep-refuse', 'keep:refuse',
    'var:ok', 'var:refuse', 'var:use',
    'lift:ok', 'lift:refuse-pool', 'lift:refuse-odd', 'ret:ok', 'ret:refuse', 'str:lift', 'str:ret-copy',
    'owner:new', 'owner:store', 'owner:read', 'owner:named', 'owner:named-use', 'owner:del', 'del:readonly',
]


class Checker:
    def __init__(self, prog, mutate=None):
        self.prog, self.mut = prog, mutate
        self.ann = {}  # id(let statement) -> Info, for the interpreter's oracle
        self.call_ann = {}  # id(call) -> which arguments were taken as clean
        self.call_sig = {}  # id(call) -> the parameters the call rule established the contract of
        self.gds = []  # the depths of the taskgroups around the statement
        self.call_paths = {}  # id(call) -> the path of each argument, for the K oracle
        self.store_paths = {}  # id(store) -> the path of the collection it adds to
        self.loop_paths = {}  # id(for) -> the path of the collection it reads
        self.view_paths = {}  # id(view expression) -> the path of the list it views
        self.iters = []  # the paths of the collections the loops around the statement read in place
        self.views = {}  # views in scope: name -> (path of the list, loops around its binding)
        self.later = []  # the statements after the one being checked, in each block around it
        self.bodies = []  # the bodies of the loops around the statement
        self.older = set()
        self.hits = collections.Counter()
        self.facts = {}  # id(var declaration) -> (r, S): what any value ever given to it may be (3.18)

    def assign(self, info, e, env, k, marks, what):
        """a value for the var `info`: it must live as long as the block the var is in (never a slot's address);
        its sources join the var's"""
        key, d = info.var
        self.no_view(e, env, what)
        ty, r, S, _ = self.expr(e, env, k, marks)
        if ty == 'int' or ty == 'void' or ty[0] != 'ref' or not fits(ty, info.ty[1]):
            raise IllTyped('%s: type' % what)
        if self.mut != 'var-rank' and r != -1 and (r % 2 == 1 or r > 2 * d):
            self.hits['var:refuse'] += 1
            raise Refuse('%s: a value of rank %d for a var of depth %d' % (what, r, d))
        self.hits['var:ok'] += 1
        self.widen(info, r, S if self.mut != 'var-sources' else frozenset())

    def widen(self, info, r, S):
        key = info.var[0]
        r0, S0 = self.facts[key]
        new = (join(r0, r), S0 | S)
        self.facts[key] = new
        info.r, info.S = new

    def judge(self, vr, vS, lam, SP, marks, what):
        m = self.mut
        h = self.hits
        if vr == -1 and not vS:
            h['judge:nil'] += 1
            return
        if not SP:
            if vS:
                h['judge:numeric-S'] += 1
                raise Refuse('%s: a parameter-derived value into local memory' % what)
            if m == 'numeric':
                return
            if vr % 2 == 1 and vr != -1 and m != 'odd':
                h['judge:numeric-odd'] += 1
                raise Refuse('%s: the address of a slot is stored' % what)
            if lam is None:
                lam = 0 if m != 'unknown0' else 10 ** 6
            if vr > max(lam, 0) and m != 'unknown0':
                h['judge:numeric-rank'] += 1
                raise Refuse('%s: rank %d into memory of rank %d' % (what, vr, max(lam, 0)))
            h['judge:numeric-ok'] += 1
            return
        if vr > 0:
            h['judge:passup-rank'] += 1
            raise Refuse('%s: rank %d into a parameter\'s memory' % (what, vr))
        # (an odd rank is >= 1, so the test above has refused it: a slot's address is never passed up)
        for p in SP:
            if 'mut' not in marks[p] and m != 'passup-mut':
                h['judge:passup-mut'] += 1
                raise Refuse('%s: %s is not mut' % (what, p))
            if vr == 0 and 'into' not in marks[p] and m != 'passup-into':
                h['judge:passup-into'] += 1
                raise Refuse('%s: %s is not into' % (what, p))
        for q in vS:
            if 'keep' not in marks[q] and m != 'passup-keep':
                h['judge:passup-keep'] += 1
                raise Refuse('%s: %s is not keep' % (what, q))
        if vr == 0:
            h['judge:passup-r0'] += 1
        if vS:
            h['judge:passup-S'] += 1
        h['judge:passup-ok'] += 1

    def src_free(self, g):
        """src_bits == 0: no parameter's type can hold the result's"""
        if self.mut == 'made-src':
            return True  # (not needed: see REDUNDANT)
        return all(not isref(pt) or g['ret'] not in reaches(pt[1]) for _, _, pt in g['params'])

    def made_call(self, e):
        """a direct call of a function that gives back memory it made itself, in the arena it is
        called in (escape.c made_call)"""
        if e[0] != 'call':
            return False
        g = self.prog['funcs'].get(e[1])
        if g is None or g['ret'] is None:
            return False
        if self.mut == 'made':
            return True
        return self.made.get(e[1], False) and self.src_free(g)

    def made_pass(self):
        """made(g): every return of g is a literal made by new, a local of the function's own level
        that is fresh or made, or a made call. Starts false and is recomputed until nothing changes;
        every dependence is monotone, so this is the least fixpoint (escape.c rmade)."""
        self.made = {n: False for n in self.prog['funcs']}
        ch = True
        while ch:
            ch = False
            for n, g in self.prog['funcs'].items():
                if g['ret'] is None:
                    continue
                good, total = 0, 0

                def walk(stmts, depth, local):
                    nonlocal good, total
                    local = set(local)  # (sibling blocks may use one name for different things)
                    for s_ in stmts:
                        t = s_[0]
                        if t == 'let' and depth == 0:
                            if s_[2][0] == 'new' or self.made_call(s_[2]):
                                local.add(s_[1])
                        elif t == 'pool':
                            walk(s_[1], depth + 1, local)
                        elif t in ('group', 'loop'):
                            walk(s_[1], depth, local)
                        elif t == 'if':
                            walk(s_[2], depth, local)
                            walk(s_[3], depth, local)
                        elif t == 'for':
                            walk(s_[3], depth, local)
                        elif t == 'ret':
                            total += 1
                            e = s_[1]
                            if depth == 0 and (e[0] == 'new' or (e[0] == 'var' and e[1] in local) or self.made_call(e)):
                                good += 1
                walk(g['body'], 0, set())
                now = total > 0 and good == total
                if now != self.made[n]:
                    self.made[n] = now
                    ch = True
        for n, v in self.made.items():
            if v:
                self.hits['made:fn'] += 1

    def older_pass(self, body, params):
        """CORE.md 3.6 (the finer rule 23): the locals that may hold, or be reached from,
        something not made new for them. gxc computes this per function, without order
        (escape.c older_of, older_bind, older_into); a local made by new in a pool and not in this set
        is clean. A variable used as a value (bound, stored, in a literal, an argument of a call
        whose result is used) is older and makes what it goes into older; a call stores its keep
        arguments through its mut and into arguments."""
        marks = set()
        funcs = self.prog['funcs']
        mut = self.mut

        def sty(e, env):
            t = e[0]
            if t == 'int':
                return 'int'
            if t == 'nil':
                return None
            if t in ('lit', 'fresh'):
                return 'Str'
            if t in ('var', 'addr', 'view'):
                i = env.get(e[1])
                return None if i is None else ('int' if i == 'int' else i[1])
            if t == 'load':
                b = sty(e[1], env)
                ft = STRUCTS[b][e[2]] if b in STRUCTS else None
                return 'int' if ft == 'int' else (ft[1] if ft else None)
            if t == 'new':
                return e[1]
            if t == 'lift':
                return sty(e[1], env)
            if t == 'call':
                g = funcs.get(e[1])
                return g['ret'] if g else None
            return None

        def root(e):
            while e[0] == 'load':
                e = e[1]
            return e[1] if e[0] in ('var', 'addr') else None

        def ov(e, env):
            if sty(e, env) == 'int':
                return 0
            t = e[0]
            if t in ('nil', 'int', 'lit', 'fresh'):  # a string made here, or static: nothing older
                return 0
            if t in ('var', 'addr', 'view'):
                marks.add(e[1])
                return 1
            if t == 'load':
                return ov(e[1], env)
            if t == 'new':
                res = 0
                for f, x in e[2]:
                    res |= ov(x, env)
                return res
            if t == 'lift':
                ov(e[1], env)
                return 1
            if t == 'call':
                for a in e[2]:
                    ov(a, env)
                refs = any(sty(a, env) != 'int' for a in e[2])
                return 0 if (self.made_call(e) and (not refs or mut == 'made-args')) else 1
            return 1

        def calls(e, env):
            t = e[0]
            if t == 'load':
                calls(e[1], env)
            elif t == 'new':
                for f, x in e[2]:
                    calls(x, env)
            elif t == 'lift':
                calls(e[1], env)
            elif t == 'call':
                for a in e[2]:
                    calls(a, env)
                g = funcs.get(e[1])
                if g is None:  # a call through a function value: any argument may be stored through any other
                    for a in e[2]:
                        x = root(a)
                        if x:
                            marks.add(x)
                if g:
                    ps = g['params']
                    for i, (pn, pm, pt) in enumerate(ps):
                        if not isref(pt) or 'mut' not in pm or is_leaf(pt[1]):
                            continue
                        for j, (qn, qm, qt) in enumerate(ps):
                            if not isref(qt) or 'keep' not in qm:
                                continue
                            if i != j and ov(e[2][j], env) and mut != 'clean-keep':  # (an argument stored in itself reaches nothing new)
                                x = root(e[2][i])
                                if x:
                                    marks.add(x)

        def walk(stmts, env):
            env = dict(env)
            for s_ in stmts:
                t = s_[0]
                if t in ('let', 'decl'):
                    r_ = ov(s_[2], env)
                    calls(s_[2], env)
                    if r_ and mut != 'clean-store':
                        marks.add(s_[1])
                    ty_ = sty(s_[2], env)
                    env[s_[1]] = 'int' if ty_ == 'int' else ('ref', ty_)
                elif t == 'set':  # x = e: what e uses is held by x too
                    r_ = ov(s_[2], env)
                    calls(s_[2], env)
                    if r_ and mut != 'clean-store':
                        marks.add(s_[1])
                elif t == 'loop':
                    walk(s_[1], env)
                elif t == 'if':
                    walk(s_[2], env)
                    walk(s_[3], env)
                elif t == 'lets':
                    r_ = 0
                    for f, x in s_[3]:
                        r_ |= ov(x, env)
                        calls(x, env)
                    if r_ and mut != 'clean-store':
                        marks.add(s_[1])
                    env[s_[1]] = ('stack', s_[2])
                elif t == 'store':
                    r_ = ov(s_[3], env)
                    calls(s_[3], env)
                    if r_ and mut != 'clean-store':
                        marks.add(s_[1])
                elif t in ('pool', 'group'):
                    walk(s_[1], env)
                elif t == 'for':  # for p in c: p is c's element, as let p = c.e
                    ov(('load', ('var', s_[2]), 'e'), env)
                    marks.add(s_[1])
                    ev_ = dict(env)
                    ev_[s_[1]] = ('ref', STRUCTS[ev_[s_[2]][1]]['e'][1] if s_[2] in ev_ and ev_[s_[2]] != 'int' else None)
                    walk(s_[3], ev_)
                elif t in ('ret', 'expr', 'spawn', 'par'):
                    calls(s_[1], env)
        env0 = {pn: ('ref', pt[1]) for pn, pm, pt in params if isref(pt)}
        walk(body, env0)
        return marks

    # expressions: -> (type, r, S, lo); type 'int' | ('ref', S|None)
    def expr(self, e, env, k, marks):
        t = e[0]
        if t == 'int':
            return ('int', -1, frozenset(), None)
        if t == 'nil':
            return (('ref', None), -1, frozenset(), None)
        if t == 'lit':  # a string literal: static (3.19)
            return (('ref', 'Str'), -1, frozenset(), None)
        if t == 'fresh':  # a new string in the current arena: concatenation, interpolation, string(b), ...
            return (('ref', 'Str'), 2 * k, frozenset(), 2 * k)
        if t == 'var':
            i = env.get(e[1])
            if i is None and e[1] in self.prog['funcs']:  # a function's name as a value: no memory
                return (fn_type(self.prog['funcs'][e[1]]), -1, frozenset(), None)
            if i is None or i.ty[0] == 'stack':
                raise IllTyped('var %s' % e[1])
            if i.var:
                self.hits['var:use'] += 1
            if i.named:  # an owner's entry read in place: each use is a copy made here (3.20)
                self.hits['owner:named-use'] += 1
                return (i.ty, 2 * k, frozenset(), 2 * k)
            return (i.ty, i.r, i.S, i.lo)
        if t == 'addr':
            i = env.get(e[1])
            if i is None or i.ty[0] != 'stack':
                raise IllTyped('addr %s' % e[1])
            return (('ref', i.ty[1]), 2 * i.b + 1, frozenset(), 2 * i.b + 1)
        if t == 'load':
            s, r, S = self.base(e[1], env, k, marks)
            ft = STRUCTS[s].get(e[2])
            if ft is None:
                raise IllTyped('field %s' % e[2])
            if ft == 'int':
                return ('int', -1, frozenset(), None)
            if s == OWNER:  # an owner's element is copied out, into the arena current here (3.20)
                self.hits['owner:read'] += 1
                return (ft, 2 * k, frozenset(), 2 * k)
            return (ft, down(r), S, None)
        if t == 'new':
            s = e[1]
            held = self.fields(s, e[2], env, k, marks, 2 * k, 'new %s' % s, True)
            return (('ref', s), 2 * k, held, 2 * k)
        if t == 'lift':
            ty, r, S, _ = self.expr(e[1], env, k, marks)
            if ty == 'int' or ty[0] == 'fn':
                raise IllTyped('lift int')
            if k < 1:
                self.hits['lift:refuse-pool'] += 1
                raise Refuse('lift outside a pool')
            if ty[1] == 'Str':  # a string is copied wherever it is: the copy is the arena's under the pool, nobody's else
                self.hits['str:lift'] += 1
                return (ty, 2 * k - 2, frozenset(), None)
            if r % 2 == 1 and r != -1:
                self.hits['lift:refuse-odd'] += 1
                raise Refuse('lift of a slot address')
            self.hits['lift:ok'] += 1
            r2 = min(r, 2 * k - 2) if r >= 0 else r
            return (ty, r2, S, None)
        if t == 'view':  # view(c): the storage of the list c, a pointer into it (second-class: 3.17)
            i = env.get(e[1])
            if i is None or i.ty == 'int' or i.ty[0] != 'ref' or i.ty[1][:2] != 'L_' or i.viewof:
                raise IllTyped('view of what is not a list')
            self.view_paths[id(e)] = self.path_of(('var', e[1]), env)
            return (i.ty, i.r, i.S, None)
        if t == 'call':
            return self.call(e, env, k, marks)
        raise IllTyped(str(e))

    def base(self, e, env, k, marks):
        """The struct, rank and sources of what a load goes through."""
        if e[0] == 'var':
            i = env.get(e[1])
            if i is None:
                raise IllTyped('var %s' % e[1])
            if i.ty[0] == 'stack':
                return (i.ty[1], 2 * i.b + 1, frozenset())
            if i.ty == 'int' or i.ty[0] == 'fn' or i.ty[1] is None:
                raise IllTyped('load through %s' % e[1])
            return (i.ty[1], i.r, i.S)
        ty, r, S, _ = self.expr(e, env, k, marks)
        if ty == 'int' or ty[0] == 'fn' or ty[1] is None:
            raise IllTyped('load through nil or int')
        return (ty[1], r, S)

    def fields(self, s, given, env, k, marks, lam, what, hold=False):
        """The fields of a literal of s. With hold (a `new`), a value that comes from a parameter may be
        stored (E2b, CORE.md 3.10): the object then has those parameters among its sources, and
        so has whatever is loaded from it. Returns those sources."""
        d = dict(given)
        held = frozenset()
        if set(d) != set(STRUCTS[s]):
            raise IllTyped('fields of %s' % s)
        for f, ft in STRUCTS[s].items():
            if ft != 'int':
                self.no_view(d[f], env, 'new %s.%s' % (s, f))
            ty, r, S, _ = self.expr(d[f], env, k, marks)
            if ft == 'int':
                if ty != 'int':
                    raise IllTyped('int field')
            else:
                if ty == 'int' or ty[0] == 'fn' or not fits(ty, ft[1]):
                    raise IllTyped('ref field type')
                if s == OWNER:  # the owner copies it: nothing is judged, nothing held (3.20)
                    self.hits['owner:new'] += 1
                    continue
                if hold:
                    if self.mut != 'new-keep':  # what an object holds may be loaded as an arena's: never a slot's address
                        for q in S:
                            if 'keep' not in marks[q]:
                                self.hits['new:keep-refuse'] += 1
                                raise Refuse('%s.%s: %s is put into a new object, and is not keep' % (what, f, q))
                    held |= S
                    S = frozenset()
                self.judge(r, S, lam, frozenset(), marks, what + '.' + f)
        return held if self.mut != 'new-src' else frozenset()

    def is_view(self, e, env):
        return e[0] == 'view' or (e[0] == 'var' and env.get(e[1]) is not None and env[e[1]].viewof is not None)

    def no_view(self, e, env, what):
        """a view is second-class: it lives in locals, never in memory or a result (E2001)"""
        if self.is_view(e, env):
            self.hits['view:refuse'] += 1
            raise Refuse('%s: a view of a list is stored or returned' % what)

    def changes(self, q, what):
        """a change of the collection (or what holds it) named by path q: refused in the body of a loop that reads it,
        and while a view of it is used later"""
        if q is None:
            return
        if self.mut != 'k-loop':
            for it in self.iters:
                if within(q, it):
                    self.hits['k:loop-refuse'] += 1
                    raise Refuse('%s: changes %s%s, which a loop around it reads in place' % (what, q[0], q[1]))
        if self.mut == 'k-view':
            return
        for name, (vp, d0) in self.views.items():
            if not within(q, vp):
                continue
            later = any(mentions(st, name) for lst in self.later for st in lst)
            in_loop = len(self.bodies) > d0 and mentions(self.bodies[d0], name)  # (a loop made after the view lasts it to its end)
            if later or in_loop:
                self.hits['k:view-refuse'] += 1
                raise Refuse('%s: changes %s%s, and the view %s of it is used after' % (what, q[0], q[1], name))

    def path_of(self, e, env):
        """the part of a variable e names (esc_excl.c path_of): a name, the address of a stack struct, a field or an element
        of one; a name bound by let to such a part stands for it. None: a literal, a call's result."""
        t = e[0]
        if t in ('var', 'addr'):
            i = env.get(e[1])
            if i is None:
                return None
            return i.path if i.path else (e[1], '')
        if t == 'load':
            b = self.path_of(e[1], env)
            return None if b is None else (b[0], b[1] + step(e[2]))
        return None

    def callee(self, e, env):
        """-> (parameters as the call rule reads them, parameters as the type says, result, what).
        A call by name: the function's own marks. A call through a value f: the marks of f's type,
        or g's own if f is bound to g and nothing else (a known callee, escape: known_callee)."""
        i = env.get(e[1])
        if i is not None and i.ty != 'int' and i.ty[0] == 'fn':
            _, sig, ret = i.ty
            typed = [('p%d' % n, pm, pt) for n, (pm, pt) in enumerate(sig)]
            if i.known and self.mut != 'no-known':
                self.hits['call:known'] += 1
                used = self.prog['funcs'][i.known]['params']
            else:
                self.hits['call:value'] += 1
                used = typed
            if self.mut == 'valmarks':
                used = [(pn, frozenset(), pt) for pn, pm, pt in used]
            return used, typed, ret, 'value %s' % e[1]
        g = self.prog['funcs'].get(e[1])
        if g is None:
            raise IllTyped('call %s' % e[1])
        return g['params'], g['params'], g['ret'], 'call %s' % e[1]

    def conv(self, ty, pt, what):
        """an argument or binding of type ty where pt is wanted"""
        if pt == 'int':
            if ty != 'int':
                raise IllTyped('int arg')
        elif pt[0] == 'fn':
            if ty == 'int' or ty[0] != 'fn':
                raise IllTyped('fn arg')
            if not (converts(ty, pt) or (self.mut == 'conv' and ty[2] == pt[2] and len(ty[1]) == len(pt[1])
                                         and all(a[1] == b[1] for a, b in zip(ty[1], pt[1])))):
                if ty[2] == pt[2] and len(ty[1]) == len(pt[1]) and all(a[1] == b[1] for a, b in zip(ty[1], pt[1])):
                    self.hits['conv:refuse'] += 1
                    raise Refuse('%s: a function with more marks than its type' % what)
                raise IllTyped('fn type')
            self.hits['conv:ok'] += 1
        else:
            if ty == 'int' or ty[0] == 'fn' or not fits(ty, pt[1]):
                raise IllTyped('arg type')

    def call(self, e, env, k, marks, gd=None):
        """gd: the depth of the taskgroup if this is a spawn (3.13): the task runs in a pool placed there"""
        params, typed, ret_, what = self.callee(e, env)
        km = k if gd is None or self.mut == 'task-into' else gd + 1  # where what the callee makes lives
        if len(params) != len(e[2]):
            raise IllTyped('call %s' % e[1])
        info = []
        for (pn, pm, pt), (_, _, tt), a in zip(params, typed, e[2]):
            if self.is_view(a, env):
                raise IllTyped('a view as an argument')
            ty, r, S, lo = self.expr(a, env, k, marks)
            self.conv(ty, tt, what)
            if gd is not None and isref(tt) and self.mut != 'task13':  # what a task can reach outlives the group
                outside = a[0] == 'addr' and getattr(env.get(a[1]), 'grp', len(self.gds)) < len(self.gds)
                if not outside and ((r % 2 == 1 and r != -1) or r > 2 * gd):  # (&y of a variable declared outside the group: 3.13)
                    self.hits['task:refuse13'] += 1
                    raise Refuse('%s: a value of rank %d for a task of the group at depth %d' % (what, r, gd))
                self.hits['task:ok13'] += 1
            info.append((pm, pt, r, S, lo))
        P = []
        for pm, pt, r, S, lo in info:
            if not isref(pt):
                P.append(None)
                continue
            flat = self.mut == 'flat' or is_flat(pt[1])
            self.hits['call:flat' if flat else 'call:nonflat'] += 1
            P.append((lo if flat else None, S))
        cl = []
        for i, a in enumerate(e[2]):
            ai = env.get(a[1]) if a[0] == 'var' else None
            if P[i] is not None and ai is not None and ai.clean:
                P[i] = (ai.lo, P[i][1])  # all it reaches was made in its own pool: the depth of its own memory
                self.hits['call:clean'] += 1
            elif P[i] is not None and k >= 1 and a[0] == 'new' and self.mut == 'call-fresh':
                P[i] = (2 * k, P[i][1])  # (the removed rule: nothing marks a literal older when a keep is stored in it)
            cl.append(bool(ai is not None and ai.clean))
        self.call_ann[id(e)] = cl
        paths = [self.path_of(a, env) for a in e[2]]
        self.call_paths[id(e)] = paths
        if self.mut != 'k-args':  # E2007: no two arguments name overlapping parts where the callee may change one
            for i in range(len(params)):
                for j in range(i + 1, len(params)):
                    ci = ('mut' in params[i][1] or 'into' in params[i][1]) and isref(params[i][2])
                    cj = ('mut' in params[j][1] or 'into' in params[j][1]) and isref(params[j][2])
                    if (ci or cj) and isref(params[i][2]) and isref(params[j][2]) and overlap(paths[i], paths[j]):
                        self.hits['k:args-refuse'] += 1
                        raise Refuse('%s: arguments %d and %d overlap, and the callee may change one' % (what, i, j))
        for i in range(len(params)):  # a callee that may change an argument may change the collection a loop reads
            if isref(params[i][2]) and ('mut' in params[i][1] or 'into' in params[i][1]):
                self.changes(paths[i], what)
        self.call_sig[id(e)] = typed if self.mut == 'valmarks' else params  # what the call rule established
        if self.mut != 'arg-keep':  # keep means kept, whatever the callee stores through: it may be in what it returns
            for pm, pt, r, S, lo in info:
                if isref(pt) and 'keep' in pm:
                    if r % 2 == 1 and r != -1:
                        self.hits['keep:refuse'] += 1
                        raise Refuse('%s keep: the address of a slot' % what)
                    for q in S:
                        if 'keep' not in marks[q]:
                            self.hits['keep:refuse'] += 1
                            raise Refuse('%s keep: %s is not keep' % (what, q))
        for i, (pm, pt, r, S, lo) in enumerate(info):
            if not isref(pt):
                continue
            if 'into' in pm and self.mut != 'call-into' and not is_leaf(pt[1]):  # (a leaf has no pointer to store what is made)
                self.hits['call:into-line'] += 1
                self.judge(2 * km, frozenset(), P[i][0], P[i][1], marks, what + ' into')
        for i, (pm, pt, r, S, lo) in enumerate(info):
            if not isref(pt) or not ('mut' in pm or 'into' in pm) or is_leaf(pt[1]):
                continue  # (a leaf has no pointer to store through)
            for j, (qm, qt, rj, Sj, loj) in enumerate(info):
                if not isref(qt) or 'keep' not in qm:
                    continue
                if self.mut != 'call-keep':
                    self.hits['call:keep-line'] += 1
                    self.judge(rj, Sj, P[i][0], P[i][1], marks, what + ' keep')
        if self.mut != 'passmut':  # what is read-only is not given where it may be written (G: E1086, E1109)
            for i, (pm, pt, r, S, lo) in enumerate(info):
                if isref(pt) and ('mut' in pm or 'into' in pm):
                    self.hits['call:mut-line'] += 1
                    for q in S:
                        if 'mut' not in marks[q]:
                            raise Refuse('%s: %s is not mut, and is given for a mut parameter' % (what, q))
        if ret_ is None:
            return ('void', -1, frozenset(), None)
        rr, RS = 2 * k, frozenset()
        if self.mut != 'sources':
            for pm, pt, r, S, lo in info:
                if isref(pt):
                    rr = max(rr, r) if self.mut == 'join' else join(rr, r)
                    RS = RS | S
        return (('ref', ret_), rr, RS, None)

    # statements
    def stmts(self, body, env, k, marks, ret):
        env = dict(env)
        saved = dict(self.views)
        for i, s in enumerate(body):
            self.later.append(body[i + 1:])
            self.stmt(s, env, k, marks, ret)
            self.later.pop()
        self.views = saved  # (a view goes out of scope with its block)

    def stmt(self, s, env, k, marks, ret):
        t = s[0]
        if t == 'let':
            ty, r, S, lo = self.expr(s[2], env, k, marks)
            if ty == 'void' or (ty != 'int' and ty[1] is None):
                raise IllTyped('let of void or nil')
            known = None
            if ty != 'int' and ty[0] == 'fn':
                x = s[2]
                known = x[1] if x[0] == 'var' and x[1] in self.prog['funcs'] and x[1] not in env else (
                    env[x[1]].known if x[0] == 'var' and x[1] in env else None)
                if len(s) > 3:  # let f fn(..) = g: g taken as a wider type
                    self.conv(ty, s[3], 'let %s' % s[1])
                    ty = s[3]
            mc = s[2][0] == 'call' and self.made_call(s[2])
            if mc:
                lo = 2 * k  # y := f(..) of a made function: its own memory is where y was made
                self.hits['made:call'] += 1
            named = (s[2][0] == 'load' and s[2][1][0] == 'var' and env.get(s[2][1][1]) is not None and
                     env[s[2][1][1]].ty != 'int' and env[s[2][1][1]].ty[0] == 'ref' and env[s[2][1][1]].ty[1] == OWNER)
            env[s[1]] = Info(ty, r, S, lo, known=known, path=(self.path_of(s[2], env) if ty != 'int' and ty[0] == 'ref' and not named else None))
            env[s[1]].named = named
            if named:
                self.hits['owner:named'] += 1
            if s[2][0] == 'view' or (s[2][0] == 'var' and env.get(s[2][1]) is not None and env[s[2][1]].viewof):
                cp_ = self.path_of(('var', s[2][1]), env) if s[2][0] == 'view' else env[s[2][1]].viewof
                env[s[1]].viewof = cp_
                self.views[s[1]] = (cp_, len(self.bodies))
            env[s[1]].clean = ((s[2][0] == 'new' or mc) and k >= 1 and (s[1] not in self.older or self.mut == 'clean'))
            self.ann[id(s)] = env[s[1]]
        elif t == 'decl':  # var x = e
            ty, r, S, _ = self.expr(s[2], env, k, marks)
            if ty == 'int' or ty == 'void' or ty[0] != 'ref' or ty[1] is None or ty[1][:2] in ('L_', 'P_'):
                raise IllTyped('var of what is not a reference to a struct')
            if self.mut == 'var-flow':
                self.facts[id(s)] = (-1, frozenset())
            else:
                self.facts.setdefault(id(s), (-1, frozenset()))
            info = Info(ty, *self.facts[id(s)], None)
            info.var = (id(s), k)
            self.assign(info, s[2], env, k, marks, 'var %s' % s[1])
            if self.mut == 'var-sources':
                self.facts[id(s)] = (self.facts[id(s)][0], self.facts[id(s)][1] | S)
                info.r, info.S = self.facts[id(s)]
            env[s[1]] = info
            if self.mut == 'var-clean' and s[2][0] == 'new' and k >= 1:
                info.clean, info.lo = True, 2 * k
            self.ann[id(s)] = info
        elif t == 'set':  # x = e
            info = env.get(s[1])
            if info is None or not info.var:
                raise IllTyped('assignment to what is not a var')
            self.assign(info, s[2], env, k, marks, '%s =' % s[1])
            self.ann[id(s)] = info
        elif t == 'loop':
            self.bodies.append(s[1])  # (a view made before the loop and used in it is used again after a change in it)
            self.stmts(s[1], env, k, marks, ret)
            self.bodies.pop()
        elif t == 'if':
            self.stmts(s[2], env, k, marks, ret)
            self.stmts(s[3], env, k, marks, ret)
        elif t == 'lets':
            if s[2] == OWNER:
                raise IllTyped('an owner is an arena object, not a stack struct (3.20)')
            self.fields(s[2], s[3], env, k, marks, 2 * k + 1, 'stack %s' % s[2])
            env[s[1]] = Info(('stack', s[2]), 2 * k + 1, frozenset(), 2 * k + 1, k)
            env[s[1]].grp = len(self.gds)  # the taskgroups open where it is declared (a task may be given &y if it is outside)
            self.ann[id(s)] = env[s[1]]
        elif t == 'store':
            i = env.get(s[1])
            if i is None:
                raise IllTyped('store root')
            if i.ty[0] == 'stack':
                cur, SP, lam = i.ty[1], frozenset(), (2 * i.b + 1 if len(s[2]) == 1 else None)
            elif i.ty == 'int' or i.ty[0] == 'fn' or i.ty[1] is None:
                raise IllTyped('store through int')
            else:
                cur, SP, lam = i.ty[1], i.S, (i.lo if len(s[2]) == 1 else None)
            for f in s[2][:-1]:
                ft = STRUCTS[cur].get(f)
                if ft is None or ft == 'int':
                    raise IllTyped('path')
                cur = ft[1]
            if s[2][-1] == 'e+' and env[s[1]].viewof is not None:
                raise IllTyped('add to a view')
            self.no_view(s[3], env, 'store')
            if s[2][-1] == 'e+' or (cur[:2] == 'P_' and len(s[2]) >= 1 and re.fullmatch(r'e\d*', s[2][-1])):
                # an append changes a list's length; a store into a map inserts or overwrites an entry
                bp = self.path_of(('var', s[1]), env)
                for f in s[2][:-1]:
                    bp = None if bp is None else (bp[0], bp[1] + step(f))
                self.store_paths[id(s)] = bp
                self.changes(bp, 'store')
            ft = STRUCTS[cur].get(s[2][-1])
            if ft is None:
                raise IllTyped('field')
            ty, r, S, _ = self.expr(s[3], env, k, marks)
            if SP and self.mut not in ('readonly', 'passup-mut'):  # a write through what is read-only (G: E1270), whatever is written, nil included
                for p in SP:
                    if 'mut' not in marks[p]:
                        self.hits['store:readonly'] += 1
                        raise Refuse('store: %s is not mut' % p)
            if ft == 'int':
                if ty != 'int':
                    raise IllTyped('int store')
                for p in SP:
                    if 'mut' not in marks[p]:
                        raise Refuse('int store: %s is not mut' % p)
            else:
                if ty == 'int' or ty == 'void' or ty[0] == 'fn' or not fits(ty, ft[1]):
                    raise IllTyped('store type')
                if cur == OWNER:  # the owner copies the string: nothing to judge (the write itself needed mut, above)
                    self.hits['owner:store'] += 1
                else:
                    self.judge(r, S, lam, SP, marks, 'store')
        elif t == 'del':  # c.del(i): the entry is removed, its copy freed (3.20)
            i = env.get(s[1])
            if i is None or i.ty == 'int' or i.ty[0] != 'ref' or i.ty[1] != OWNER:
                raise IllTyped('del of what is not an owner')
            for p in i.S:
                if 'mut' not in marks[p]:
                    self.hits['del:readonly'] += 1
                    raise Refuse('del: %s is not mut' % p)
            self.hits['owner:del'] += 1
        elif t == 'pool':
            self.stmts(s[1], env, k + 1, marks, ret)
        elif t == 'group':
            self.gds.append(k)  # a taskgroup is a block at this depth, with no arena of its own
            self.stmts(s[1], env, k, marks, ret)
            self.gds.pop()
        elif t == 'for':  # for p in c: the body reads c in place, p is an element of it (E2008, E2009)
            c = env.get(s[2])
            if c is None or c.ty == 'int' or c.ty[0] != 'ref' or c.ty[1][:2] not in ('L_', 'P_') or c.viewof or c.ty[1] == OWNER:
                raise IllTyped('for over what is not a collection (an owner is not read in place: 3.20)')
            env2 = dict(env)
            cp = self.path_of(('var', s[2]), env)
            env2[s[1]] = Info(('ref', STRUCTS[c.ty[1]]['e'][1]), down(c.r), c.S, None, path=(cp[0], cp[1] + '[]'))
            self.loop_paths[id(s)] = cp
            self.iters.append(cp)
            self.bodies.append(s[3])
            self.stmts(s[3], env2, k, marks, ret)
            self.bodies.pop()
            self.iters.pop()
        elif t == 'par':  # parallel g(a): two workers run g(a), reading what they share (3.14)
            g = self.prog['funcs'].get(s[1][1]) if s[1][0] == 'call' else None
            if g is None or len(g['params']) != 1 or not isref(g['params'][0][2]) or len(s[1][2]) != 1:
                raise IllTyped('parallel')
            self.hits['par'] += 1
            if ({'mut', 'into'} & g['params'][0][1]) and self.mut != 'par':  # rule 10: a worker writes only memory of its own
                self.hits['par:refuse'] += 1
                raise Refuse('parallel %s: the worker may write through what the workers share' % s[1][1])
            self.call(s[1], env, k, marks)
        elif t == 'spawn':
            if not self.gds or s[1][0] != 'call':
                raise IllTyped('spawn')
            g = self.prog['funcs'].get(s[1][1])
            if g is not None and g['ret'] is not None:
                raise IllTyped('a spawned function returns nothing')
            self.hits['spawn'] += 1
            self.call(s[1], env, k, marks, self.gds[-1])
        elif t == 'ret':
            self.no_view(s[1], env, 'return')
            ty, r, S, _ = self.expr(s[1], env, k, marks)
            if ret is None or ty == 'int' or ty == 'void' or ty[0] == 'fn' or not fits(ty, ret):
                raise IllTyped('return type')
            if ret == 'Str' and k >= 1:  # from inside a pool the string is copied out (3.19)
                self.hits['str:ret-copy'] += 1
            elif r > 0 and self.mut != 'return':
                self.hits['ret:refuse'] += 1
                raise Refuse('return of rank %d' % r)
            self.hits['ret:ok'] += 1
        elif t == 'expr':
            self.expr(s[1], env, k, marks)
        else:
            raise IllTyped(str(s))

    def program(self):
        self.made_pass()
        for name, g in self.prog['funcs'].items():
            self.older = self.older_pass(g['body'], g['params'])
            env, marks = {}, {}
            for pn, pm, pt in g['params']:
                marks[pn] = pm
                if pt == ('ref', 'Str') and pm - {'keep'}:
                    raise IllTyped('a string is never written: %s can only be keep' % pn)
                if pt == 'int':
                    env[pn] = Info('int', -1, frozenset(), None)
                elif pt[0] == 'fn':
                    env[pn] = Info(pt, -1, frozenset(), None)
                else:
                    env[pn] = Info(pt, -1, frozenset([pn]), None)
            self.body(g['body'], env, marks, g['ret'])
        self.older = self.older_pass(self.prog['main'], [])
        self.body(self.prog['main'], {}, {}, None)

    def body(self, stmts, env, marks, ret):
        """A function's body, checked until the facts of its vars stop growing. Every refusal is monotone in
        the facts (a younger rank or more sources refuse no less), so one raised on the way stands."""
        while True:
            before = dict(self.facts)
            self.stmts(stmts, env, 0, marks, ret)
            if self.facts == before or self.mut == 'var-flow':
                return


# ------------------------------------------------------------ interpreter
class Fault(Exception):
    pass


class Panic(Exception):
    pass


class Return(Exception):
    def __init__(self, v):
        self.v = v


class OracleFault(Fault):
    pass


class KFault(Exception):
    """a break of K that is not a memory fault: two arguments share an object where one may be changed, a view
    is used after its list moved. same: the paths the checker compares overlap, so it should have refused; otherwise two
    names whose paths do not overlap reach one object through memory (K2, INVARIANTS 7), a documented limit"""
    def __init__(self, msg, same):
        super().__init__(msg)
        self.same = same


class Obj:
    __slots__ = ('s', 'home', 'f', 'dead', 'cap', 'gen', 'snaps', 'realloc')

    def __init__(self, s, home, f):
        self.s, self.home, self.f, self.dead = s, home, f, False
        self.cap, self.gen, self.snaps, self.realloc = max(1, len(f)), 0, {}, None  # a list's storage: capacity, which array


class Named:
    """a name for an owner's entry (3.20, G: `x := m[k]`): it reads the owner's copy in place, so the copy is kept
    until the name's block ends even if the owner replaces or deletes it; each use of the name is a copy"""
    __slots__ = ('obj',)

    def __init__(self, obj):
        self.obj = obj


LOOPS = 3  # how often the interpreter runs the body of a `loop`


def call_of(s):
    """the call a statement makes at its top, or None"""
    e = s[1] if s[0] == 'expr' else (s[2] if s[0] in ('let', 'decl', 'set') else None)
    return e if e is not None and e[0] == 'call' else None


class View:
    """a view of a list's storage (G: l[a..b], *l): the array it was made from, which stops being the list's when the list
    moves (3.17)"""
    __slots__ = ('obj', 'gen', 'path', 'act')

    def __init__(self, obj, path, act):
        self.obj, self.gen, self.path, self.act = obj, obj.gen, path, act


class Machine:
    def __init__(self, prog, mutate=None, ann=None, call_ann=None, call_sig=None, call_paths=None,
                 store_paths=None, loop_paths=None, view_paths=None):
        self.prog = prog
        self.call_paths = call_paths
        self.store_paths, self.loop_paths, self.view_paths = store_paths, loop_paths, view_paths
        self.cur = {}  # the statement being run at each depth of activations
        self.call_ann = call_ann
        self.call_sig = call_sig or {}
        self.nocopy = mutate == 'lift-nocopy'
        self.mut = mutate
        self.static = Obj('Str', ('G', -1), {})  # the literals: never freed, older than every arena
        self.ann = ann
        self.heap = []
        self.blocks = []  # (id, has_arena, scope)
        self.nid = 0
        self.acts = []  # activations: body block index, entry arena key, parameter objects
        self.groups = []  # taskgroups being run: the tasks spawned in each, started when it ends
        self.pins = {}  # id(an owner's copy) -> how many names read it in place
        self.pending = {}  # id -> a copy its owner let go of while a name still reads it: freed when the last name ends
        self.mapw = {}  # id(map object) -> the stores into it so far (an overwrite is a change)
        self.loops = []  # the loops being run: the collection, its length at the start, the activation, its path
        self.shared = None  # ids of the objects the workers of a parallel share: a write to one is a race

    # -- the oracles: the lemmas of CORE.md section 8, checked on the real state
    def key(self, o):
        if o.home[0] == 'G':
            return (-1, 0)
        for i, b in enumerate(self.blocks):
            if b[0] == o.home[1]:
                return (i, 0 if o.home[0] == 'A' else 1)
        return None  # dead

    def reach(self, o):
        out, st = [], [o]
        seen = set()
        while st:
            x = st.pop()
            if not isinstance(x, Obj) or x.dead or id(x) in seen:
                continue
            seen.add(id(x))
            out.append(x)
            st.extend(x.f.values())
        return out

    def contract(self, g, args, e):
        """Contract(A) at entry, CORE.md 8.3, as the call rule establishes it.
        (K0) with a mut parameter, a keep argument has an arena home.
        (P)  a keep argument's reach is no younger than the memory of a flat mut parameter
             (its own object) and, for a non-flat one, than every ref-holding object in its world.
        (B)  every world given for a non-flat into parameter is no older than the entry arena; and, if
             there is also a keep argument (it can connect worlds), one band: keep reach <= eps <=
             ref-holding memory of the keep worlds and of the non-flat mut worlds, eps <= e
             (eps = e if one is into).
        (K3) a flat into parameter with a reference field is no older than the entry arena."""
        ps = [(pn, pm, pt, a) for (pn, pm, pt), a in zip(g['params'], args)
              if pt != 'int' and isinstance(a, Obj)]
        muts = [x for x in ps if 'mut' in x[1] and not is_leaf(x[2][1])]  # a leaf is no place to store a pointer
        if not muts:
            return None  # nothing can be stored through a parameter: nothing to promise
        keeps = [(x, self.reach(x[3])) for x in ps if 'keep' in x[1]]
        maxk = None
        for (pn, pm, pt, a), R in keeps:
            if a.home[0] == 'S':
                return 'K0: keep argument %s is in slots' % pn
            for o in R:
                k = self.key(o)
                maxk = k if maxk is None else max(maxk, k)
        into_nf, refh, intoh = False, [], []
        for pn, pm, pt, a in muts:
            R = self.reach(a)
            if is_flat(pt[1]):
                if 'into' in pm and not is_leaf(pt[1]) and self.key(a) < e:
                    return 'K3: flat into argument %s is older than the entry arena' % pn
                for (qn, qm, qt, qa), QR in keeps:
                    if any(self.key(o) > self.key(a) for o in QR):
                        return 'P: keep %s reaches memory younger than flat mut %s' % (qn, pn)
            else:
                refh += [o for o in R if not is_leaf(o.s)]
                if 'into' in pm:
                    into_nf = True
                    intoh += [o for o in R if not is_leaf(o.s)]
        if intoh and min(self.key(o) for o in intoh) < e:
            return 'B: a world given for into holds memory older than the entry arena'
        if refh and keeps:  # a keep argument can connect worlds: one band for all of them
            for (qn, qm, qt, qa), QR in keeps:
                refh += [o for o in QR if not is_leaf(o.s)]
            minr = min(self.key(o) for o in refh)
            if maxk is not None and maxk > e:
                return 'K0: a keep argument reaches memory younger than the entry arena'
            if maxk is not None and maxk > minr:
                return 'B: no common band: keep reach up to %s, ref-holding memory from %s' % (maxk, minr)
            if into_nf and e > minr:
                return 'B: into on non-flat memory older than the entry arena'
        return None

    def kappa(self, r):
        a = self.acts[-1]
        if r == 0:
            return a['e']
        return (a['body'] + r // 2, r % 2)

    def sat(self, name, v, info):
        """Lemma E: a bound value satisfies the (r, S, lo) the checker recorded."""
        if not isinstance(v, Obj):
            return
        if v.dead:
            raise OracleFault('abstraction: %s is bound to a freed object' % name)
        if v.home[0] == 'G':
            return
        a = self.acts[-1]
        k = self.key(v)
        if info.S:
            for p in info.S:
                if p in a['params'] and v in self.reach(a['params'][p]):
                    return
        if info.r < 0:
            raise OracleFault('abstraction: %s is not nil and not in a parameter\'s world' % name)
        if k > self.kappa(info.r) or k < a['e']:
            raise OracleFault('abstraction: %s has key %s, expected %s..%s (rank %d)' % (
                name, k, a['e'], self.kappa(info.r), info.r))
        if info.lo is not None and k < self.kappa(info.lo):
            raise OracleFault('abstraction: %s has key %s, older than lo %d' % (name, k, info.lo))

    def push(self, arena):
        self.nid += 1
        sc = {}
        self.blocks.append((self.nid, arena, sc))
        return sc

    def arena_idx(self, below=None):
        i = len(self.blocks) - 1 if below is None else below - 1
        while i >= 0:
            if self.blocks[i][1]:
                return i
            i -= 1
        raise Fault('no arena')

    def unpin(self, names):
        """the names of an owner's entries end with their block: a copy the owner let go of meanwhile is freed"""
        for v in names:
            if isinstance(v, Named):
                n = self.pins[id(v.obj)] = self.pins[id(v.obj)] - 1
                if not n and id(v.obj) in self.pending:
                    del self.pending[id(v.obj)]
                    v.obj.dead = True

    def release(self, c):
        """an owner lets go of the copy c (an overwrite or a delete): freed now, unless a name reads it in place"""
        if c is None or c is self.static:
            return
        if self.pins.get(id(c)) and self.mut != 'owner-nopin':
            self.pending[id(c)] = c
        else:
            c.dead = True

    def own(self, o, v):
        """the owner o takes a copy of the string v, in memory of its own (its home)"""
        if v.dead:
            raise Fault('stuck: read of a freed object')
        return v if self.mut == 'owner-nocopy-store' else self.alloc('Str', o.home[0], o.home[1], {})

    def copy_out(self, c, named=False):
        """a read of an owner's copy: a new string in the arena current here"""
        if c.dead:
            raise Fault('stuck: read of a freed object')
        return c if self.mut == ('owner-pin-nocopy' if named else 'owner-nocopy-read') else self.alloc('Str', 'A', self.blocks[self.arena_idx()][0], {})

    def pop(self):
        bid = self.blocks[-1][0]
        self.unpin(self.blocks[-1][2].values())
        self.blocks.pop()
        for o in self.heap:
            if o.home[1] == bid:
                o.dead = True
        self.scan()

    def scan(self):
        for o in self.heap:
            if o.dead:
                continue
            for f, v in o.f.items():
                if isinstance(v, Obj) and v.dead:
                    raise Fault('latent: a live %s.%s refers to a freed object' % (o.s, f))
        for _, _, sc in self.blocks:
            for n, v in sc.items():
                if isinstance(v, Obj) and v.dead:
                    raise Fault('latent: local %s refers to a freed object' % n)
                if isinstance(v, Named) and v.obj.dead:
                    raise Fault('latent: name %s reads an entry that was freed' % n)

    def alloc(self, s, kind, bid, f):
        o = Obj(s, (kind, bid), f)
        self.heap.append(o)
        return o

    def run(self):
        self.push(True)
        self.acts.append({'body': 0, 'e': (0, 0), 'params': {}})
        self.exec(self.prog['main'])
        self.acts.pop()
        self.pop()

    def lookup(self, x):
        for _, _, sc in reversed(self.blocks):
            if x in sc:
                return sc[x]
        raise Fault('unbound ' + x)

    def kcheck(self, s):
        """a loop reads its collection in place: its length may not change while the body runs (E2008, E2009)"""
        for L in self.loops:
            if L['act'] == len(self.acts) and (len(L['obj'].f) != L['n'] or self.mapw.get(id(L['obj']), 0) != L['w']):
                same = False
                if s[0] == 'store' and (s[2][-1] == 'e+' or L['obj'].s[:2] == 'P_'):
                    same = within((self.store_paths or {}).get(id(s)), L['path'])
                else:
                    call = call_of(s)
                    if call is not None:
                        g = self.prog['funcs'].get(call[1])
                        params = self.call_sig.get(id(call), g['params'] if g else [])
                        same = any(i < len(params) and ({'mut', 'into'} & params[i][1]) and
                                   within(((self.call_paths or {}).get(id(call)) or [None] * 9)[i], L['path'])
                                   for i in range(len(call[2])))
                raise KFault('a loop reads a collection in place and its length changed', same)

    def scoped(self, body):
        """a block with no arena (a loop's body, an arm of an if): its names and its slots end with it"""
        bid, _, sc = self.blocks[-1]
        names, n = set(sc), len(self.heap)
        try:
            self.exec(body)
        finally:
            self.unpin([sc[x] for x in set(sc) - names])
            for x in set(sc) - names:
                del sc[x]
        for o in self.heap[n:]:
            if o.home == ('S', bid):
                o.dead = True
        self.scan()

    def exec(self, body):
        for s in body:
            self.cur[len(self.acts)] = s
            t = s[0]
            sc = self.blocks[-1][2]
            if t == 'let':
                if self.ann is not None and id(s) in self.ann and self.ann[id(s)].named:  # a name for an owner's entry
                    c = self.get(self.lookup(s[2][1][1]), s[2][2])
                    self.pins[id(c)] = self.pins.get(id(c), 0) + 1
                    sc[s[1]] = Named(c)
                else:
                    sc[s[1]] = self.ev(s[2])
                    if self.ann is not None and id(s) in self.ann:
                        self.sat(s[1], sc[s[1]], self.ann[id(s)])
            elif t == 'decl':
                sc[s[1]] = self.ev(s[2])
                if self.ann is not None and id(s) in self.ann:
                    self.sat(s[1], sc[s[1]], self.ann[id(s)])
            elif t == 'set':
                v = self.ev(s[2])
                next(c for _, _, c in reversed(self.blocks) if s[1] in c)[s[1]] = v
                if self.ann is not None and id(s) in self.ann:
                    self.sat(s[1], v, self.ann[id(s)])
                self.scan()
            elif t == 'loop':
                for _ in range(LOOPS):
                    self.scoped(s[1])
            elif t == 'if':
                self.scoped(s[2] if s[1] else s[3])
            elif t == 'lets':
                sc[s[1]] = self.alloc(s[2], 'S', self.blocks[-1][0], self.init(s[2], s[3]))
                if self.ann is not None and id(s) in self.ann:
                    self.sat(s[1], sc[s[1]], self.ann[id(s)])
            elif t == 'store':
                o = self.lookup(s[1])
                for f in s[2][:-1]:
                    o = self.get(o, f)
                if isinstance(o, View):  # an element written through a view
                    v = self.ev(s[3])
                    if o.gen != o.obj.gen:
                        raise self.stale(o, 'a write through a view of storage the list left is lost')
                    if s[2][-1] not in o.obj.f:
                        raise Panic('index')
                    o.obj.f[s[2][-1]] = v
                    if self.loops:
                        self.kcheck(s)
                    continue
                v = self.ev(s[3])
                if o is None:
                    raise Panic('nil')
                if o.dead:
                    raise Fault('stuck: write to a freed object')
                if self.shared is not None and id(o) in self.shared:
                    raise Fault('race: a worker writes what the workers share')
                last = s[2][-1]
                if o.s[:2] == 'P_':
                    self.mapw[id(o)] = self.mapw.get(id(o), 0) + 1
                if o.s[:2] in ('L_', 'P_'):  # a collection: e+ appends, e3 is element 3 (it must be there)
                    if last == 'e+':
                        if len(o.f) >= o.cap and o.s[:2] == 'L_':  # the storage is full: the list moves to a new array
                            o.snaps[o.gen] = dict(o.f)
                            o.cap, o.gen = o.cap * 2, o.gen + 1
                            o.realloc = dict(self.cur)
                        n = len(o.f)
                        while 'e%d' % n in o.f:  # (an entry may have been deleted: a new key is free)
                            n += 1
                        last = 'e' if 'e' not in o.f else 'e%d' % n
                    elif last not in o.f:
                        raise Panic('index')
                if o.s == OWNER:  # the owner keeps a copy of its own and frees the one it replaces
                    old = o.f.get(last)
                    o.f[last] = self.own(o, v)
                    self.release(old)
                else:
                    o.f[last] = v
            elif t == 'del':
                o = self.lookup(s[1])
                if o is None:
                    raise Panic('nil')
                if o.dead:
                    raise Fault('stuck: write to a freed object')
                if s[2] not in o.f:
                    raise Panic('index')
                self.mapw[id(o)] = self.mapw.get(id(o), 0) + 1
                self.release(o.f.pop(s[2]))
            elif t == 'pool':
                self.push(True)
                try:
                    self.exec(s[1])
                except Return:
                    self.pop()
                    raise
                self.pop()
            elif t == 'for':
                c = self.lookup(s[2])
                if c is None:
                    raise Panic('nil')
                ks = sorted(c.f, key=lambda x: 0 if x == 'e' else int(x[1:]))
                self.loops.append({'obj': c, 'n': len(c.f), 'act': len(self.acts), 'path': (self.loop_paths or {}).get(id(s)),
                                   'w': self.mapw.get(id(c), 0)})
                try:
                    for key in ks:
                        sc[s[1]] = c.f[key]
                        self.exec(s[3])
                finally:
                    self.loops.pop()
            elif t == 'par':
                e = s[1]
                g = self.prog['funcs'][e[1]]
                arg = self.ev(e[2][0])
                self.shared = {id(o) for o in self.reach(arg)} if isinstance(arg, Obj) else set()
                for _ in range(2):  # each worker in an arena of its own, one after the other
                    self.push(True)
                    self.run_call(e, g, [arg])
                    self.pop()
                self.shared = None
            elif t == 'group':
                self.groups.append([])
                self.exec(s[1])
                for e, g, args in self.groups.pop():  # the tasks run when the group ends, the latest a scheduler may
                    if any(isinstance(x, Obj) and x.dead for x in args):
                        raise Fault('a task is given what was freed before it ran (rule 13)')
                    self.push(True)  # in a pool placed at the group, which ends with the task
                    self.run_call(e, g, args)
                    self.pop()
            elif t == 'spawn':
                e = s[1]
                v = next((sc[e[1]] for _, _, sc in reversed(self.blocks) if e[1] in sc), None)
                g = self.prog['funcs'][v[1] if isinstance(v, tuple) else e[1]]
                self.groups[-1].append((e, g, [self.ev(a) for a in e[2]]))  # the arguments are read now
            elif t == 'ret':
                v = self.ev(s[1])
                if isinstance(v, Obj) and v.s == 'Str' and self.mut != 'str-nocopy-return':
                    a = self.acts[-1]
                    if any(b[1] for b in self.blocks[a['body']:]):  # inside a pool: copied to the entry arena
                        v = self.alloc('Str', 'A', self.blocks[a['e'][0]][0], {})
                raise Return(v)
            elif t == 'expr':
                self.ev(s[1])
            if self.loops:
                self.kcheck(s)

    def init(self, s, given):
        d = {}
        for f, e in given:
            d[f] = self.ev(e)
        return d

    def stale(self, v, msg):
        """a use of a view whose list has moved: a break of K, same if the change that moved it is one the checker compares"""
        st = v.obj.realloc.get(v.act) if v.obj.realloc else None
        same = False
        if st is not None and v.path is not None:
            if st[0] == 'store' and st[2][-1] == 'e+':
                same = within((self.store_paths or {}).get(id(st)), v.path)
            else:
                call = call_of(st)
                if call is not None:
                    g = self.prog['funcs'].get(call[1])
                    params = self.call_sig.get(id(call), g['params'] if g else [])
                    same = any(i < len(params) and ({'mut', 'into'} & params[i][1]) and
                               within(((self.call_paths or {}).get(id(call)) or [None] * 9)[i], v.path)
                               for i in range(len(call[2])))
        return KFault(msg, same)

    def get(self, o, f):
        if isinstance(o, View):
            if o.gen == o.obj.gen:
                if f not in o.obj.f:
                    raise Panic('index')
                return o.obj.f[f]
            old = o.obj.snaps[o.gen]
            if f not in old:
                raise Panic('index')
            if o.obj.f.get(f) is not old[f]:
                raise self.stale(o, 'a view of storage the list left shows an element the list has changed')
            return old[f]
        if o is None:
            raise Panic('nil')
        if o.dead:
            raise Fault('stuck: read of a freed object')
        if f not in o.f:
            raise Panic('index')
        return o.f[f]

    def ev(self, e):
        t = e[0]
        if t == 'int':
            return e[1]
        if t == 'nil':
            return None
        if t == 'lit':
            return self.static
        if t == 'fresh':
            return self.alloc('Str', 'A', self.blocks[self.arena_idx()][0], {})
        if t == 'view':
            c = self.lookup(e[1])
            if c is None:
                raise Panic('nil')
            return View(c, (self.view_paths or {}).get(id(e)), len(self.acts))
        if t == 'var' and e[1] in self.prog['funcs'] and not any(e[1] in sc for _, _, sc in self.blocks):
            return ('fnval', e[1])
        if t == 'var' or t == 'addr':
            v = self.lookup(e[1])
            if isinstance(v, Named):  # each use of a name for an owner's entry is a copy
                return self.copy_out(v.obj, True)
            return v
        if t == 'load':
            b = self.ev(e[1])
            v = self.get(b, e[2])
            if isinstance(b, Obj) and b.s == OWNER:  # an owner's element is copied out
                return self.copy_out(v)
            return v
        if t == 'new':
            f = self.init(e[1], e[2])
            o = self.alloc(e[1], 'A', self.blocks[self.arena_idx()][0], f)
            if e[1] == OWNER:
                for k_, v in list(o.f.items()):
                    o.f[k_] = self.own(o, v)
            return o
        if t == 'lift':
            return self.lift(self.ev(e[1]))
        if t == 'call':
            return self.call(e)
        raise Fault('bad expr')

    def lift(self, v):
        if self.nocopy:
            return v
        src = self.arena_idx()
        dst = self.arena_idx(src)
        sid, did = self.blocks[src][0], self.blocks[dst][0]
        seen = {}

        def cp(o, top=False):
            if isinstance(o, Obj) and o.s == 'Str':
                if self.mut == 'str-nocopy-lift' or not (top or o.home == ('A', sid)):
                    return o
            elif not isinstance(o, Obj) or o.home != ('A', sid):
                return o
            if id(o) in seen:
                return seen[id(o)]
            n = self.alloc(o.s, 'A', did, {})
            seen[id(o)] = n
            for f, x in o.f.items():
                if o.dead:
                    raise Fault('stuck: lift of a freed object')
                n.f[f] = cp(x)
            return n
        if isinstance(v, Obj) and v.dead:
            raise Fault('stuck: lift of a freed object')
        return cp(v, True)

    def call(self, e):
        v = next((sc[e[1]] for _, _, sc in reversed(self.blocks) if e[1] in sc), None)
        g = self.prog['funcs'][v[1] if isinstance(v, tuple) else e[1]]  # through a value: the function it holds
        return self.run_call(e, g, [self.ev(a) for a in e[2]])

    def k_args(self, e, g, args):
        """E2007 on the real heap: no two arguments reach one object where the callee may change one"""
        params = self.call_sig.get(id(e), g['params'])
        paths = (self.call_paths or {}).get(id(e), [])
        for i in range(len(args)):
            for j in range(i + 1, len(args)):
                if not (isinstance(args[i], Obj) and isinstance(args[j], Obj)) or i >= len(params) or j >= len(params):
                    continue
                if not (({'mut', 'into'} & params[i][1]) or ({'mut', 'into'} & params[j][1])):
                    continue
                if {id(o) for o in self.reach(args[i]) if o.s != 'Str'} & {id(o) for o in self.reach(args[j])}:
                    pi, pj = (paths[i] if i < len(paths) else None), (paths[j] if j < len(paths) else None)
                    raise KFault('call %s: arguments %d and %d reach one object, and one may be changed' % (e[1], i, j),
                                 overlap(pi, pj))  # the paths the checker compares overlap: it should have refused

    def run_call(self, e, g, args):
        ent = (self.arena_idx(), 0)
        if self.ann is not None:
            self.k_args(e, g, args)
        if self.ann is not None:
            # the contract the caller established is that of the type the call was checked against
            bad = self.contract({'params': self.call_sig.get(id(e), g['params'])}, args, ent)
            if bad:
                raise OracleFault('contract: call %s: %s' % (e[1], bad))
            for a, c in zip(args, (self.call_ann or {}).get(id(e), [])):
                # Lemma K: a clean local reaches only what was made for it, in its own arena
                if c and isinstance(a, Obj) and any(o.home != a.home and o.home[0] != 'G' for o in self.reach(a)):
                    raise OracleFault('clean: call %s: an argument taken as clean reaches older memory' % e[1])
        sc = self.push(False)
        for (pn, _, _), v in zip(g['params'], args):
            sc[pn] = v
        self.acts.append({'body': len(self.blocks) - 1, 'e': ent,
                          'params': {pn: v for (pn, _, pt), v in zip(g['params'], args) if pt != 'int'}})
        res = None
        try:
            self.exec(g['body'])
        except Return as r:
            res = r.v
        self.acts.pop()
        self.pop()
        if isinstance(res, Obj) and res.dead:
            raise Fault('returned a freed object')
        return res


# -------------------------------------------------------------- generator
class Gen:
    def __init__(self, seed):
        self.r = random.Random(seed)
        self.n = 0
        self.writable = set()
        self.vars = set()
        self.depth = {}
        self.pref = None

    def name(self, p='v'):
        self.n += 1
        return '%s%d' % (p, self.n)

    def sname(self):
        return self.r.choice(['Leaf', 'F', 'N', 'N', 'N', 'M', 'T', 'Str'])

    def pick(self, names, scope):
        if self.pref is not None and self.r.random() < 0.75:
            near = [n for n in names if self.depth.get(n) == self.pref]
            if near:
                return self.r.choice(near)
        return self.r.choice(names)

    def gen_ref(self, scope, s, k, funcs, d=0):
        r = self.r
        for _ in range(8):
            c = r.random()
            vs = [n for n, (kind, st) in scope.items() if kind == 'ref' and st == s]
            if c < 0.03 and s != 'Str':
                return ('nil',)
            if s == 'Str' and 0.50 <= c < 0.68:
                return (r.choice(['lit', 'fresh', 'fresh']),)
            if c < 0.34 and vs:
                return ('var', self.pick(vs, scope))
            if c < 0.50:
                ys = [n for n, (kind, st) in scope.items() if kind == 'stack' and st == s]
                if ys:
                    return ('addr', self.pick(ys, scope))
            if c < 0.68 and d < 2:
                return ('new', s, self.gen_fields(scope, s, k, funcs, d + 1))
            if c < 0.80:
                ls = [(n, f) for n, (kind, st) in scope.items() if kind in ('ref', 'stack')
                      for f, t in ref_fields(st) if t == s]
                if ls:
                    n, f = r.choice(ls)
                    return ('load', ('var', n), f)
            if c < 0.88 and k >= 1 and d < 2:
                return ('lift', self.gen_ref(scope, s, k, funcs, d + 1))
            if d < 2:
                cs = [(n, g) for n, g in funcs.items() if g['ret'] == s]
                if cs:
                    n, g = r.choice(cs)
                    return ('call', n, [self.gen_arg(scope, pt, k, funcs, d + 1) for _, _, pt in g['params']])
        return ('fresh',) if s == 'Str' else ('nil',)

    def gen_fields(self, scope, s, k, funcs, d):
        out = []
        for f, t in STRUCTS[s].items():
            if t == 'int':
                out.append((f, ('int', self.r.randint(0, 9))))
            else:
                sc = scope if self.r.random() < 0.15 else {n: v for n, v in scope.items() if not n.startswith('p')}
                out.append((f, self.gen_ref(sc, t[1], k, funcs, d)))
        return out

    def gen_arg(self, scope, pt, k, funcs, d):
        if pt == 'int':
            return ('int', 1)
        return self.gen_ref(scope, pt[1], k, funcs, d)

    def decl(self, scope, name, kind, st, k):
        scope[name] = (kind, st)
        self.depth[name] = k

    def gen_store(self, scope, k, funcs):
        r = self.r
        roots = [(n, st) for n, (kind, st) in scope.items() if kind in ('ref', 'stack')]
        if not roots:
            return None
        wr = [x for x in roots if x[0] in self.writable]
        outer = [x for x in roots if self.depth.get(x[0], 0) < k]
        if outer and r.random() < 0.5:
            roots = outer
        elif wr and r.random() < 0.6:
            roots = wr
        n, st = r.choice(roots)
        path, cur = [], st
        for _ in range(r.choice([1, 1, 2, 2])):
            fs = ref_fields(cur)
            if not fs:
                break
            f, t = r.choice(fs)
            path.append(f)
            cur = t
        if not path:
            return None
        self.pref = k if k >= 1 else None
        try:
            return ('store', n, path, self.gen_ref(scope, cur, k, funcs))
        finally:
            self.pref = None

    def gen_param_store(self, scope, k, funcs):
        """a store of one parameter into another: keep/mut in the body"""
        r = self.r
        ps = [(n, st) for n, (kind, st) in scope.items() if kind == 'ref' and n.startswith('p')]
        for _ in range(6):
            if len(ps) < 1:
                return None
            a, sa = r.choice(ps)
            b, sb = r.choice(ps)
            fs = [f for f, t in ref_fields(sa) if t == sb]
            if fs:
                return ('store', a, [r.choice(fs)], ('var', b))
        return None

    def gen_stmts(self, scope, k, funcs, n, depth, infunc=False):
        scope = dict(scope)
        out = []
        r = self.r
        for _ in range(n):
            if r.random() < 0.15:
                st = self.gen_flow(scope, k, funcs, depth, infunc)
                if st:
                    out.append(st)
                    continue
            c = r.random()
            if c < 0.18:
                s = self.sname()
                x = self.name()
                e = self.gen_ref(scope, s, k, funcs)
                if e == ('nil',):
                    continue
                out.append(('let', x, e))
                self.decl(scope, x, 'ref', s, k)
            elif c < 0.32:
                s = self.sname()
                s = 'T' if s == 'Str' else s
                x = self.name('y')
                out.append(('lets', x, s, self.gen_fields(scope, s, k, funcs, 1)))
                self.decl(scope, x, 'stack', s, k)
            elif c < 0.55:
                st = self.gen_store(scope, k, funcs)
                if st:
                    out.append(st)
            elif c < 0.62 and infunc:
                st = self.gen_param_store(scope, k, funcs)
                if st:
                    out.append(st)
            elif c < 0.74 and depth < 2:
                out.append(('pool', self.gen_stmts(scope, k + 1, funcs, r.randint(2, 6), depth + 1, infunc)))
            elif c < 0.94 and funcs:
                n_, g = r.choice(list(funcs.items()))
                self.pref = k if k >= 1 else None
                out.append(('expr', ('call', n_, [self.gen_arg(scope, pt, k, funcs, 1) for _, _, pt in g['params']])))
                self.pref = None
            else:
                roots = [n for n, (kind, st) in scope.items() if kind in ('ref', 'stack') and st != 'Str']
                if roots:
                    x = self.name('t')
                    out.append(('let', x, ('load', ('var', r.choice(roots)), 'x')))
                    self.decl(scope, x, 'int', None, k)
        return out

    def gen_flow(self, scope, k, funcs, depth, infunc):
        """a var, an assignment to one in scope, a loop or an if (E9)"""
        r = self.r
        c = r.random()
        vs = [n for n in scope if n in self.vars]
        if c < 0.3:
            s = self.sname()
            x = self.name('w')
            e = self.gen_ref(scope, s, k, funcs)
            if e == ('nil',) or e[0] == 'addr':
                return None
            self.vars.add(x)
            self.decl(scope, x, 'ref', s, k)
            return ('decl', x, e)
        if c < 0.65 and vs:
            x = r.choice(vs)
            self.pref = self.depth[x] or None
            try:
                return ('set', x, self.gen_ref(scope, scope[x][1], k, funcs))
            finally:
                self.pref = None
        if depth >= 2:
            return None
        body = self.gen_stmts(scope, k, funcs, r.randint(1, 4), depth + 1, infunc)
        if c < 0.88:
            return ('loop', body)
        return ('if', r.randint(0, 1), body, self.gen_stmts(scope, k, funcs, r.randint(0, 2), depth + 1, infunc))

    def program(self):
        r = self.r
        funcs = {}
        for i in range(r.randint(1, 3)):
            params = []
            for j in range(r.randint(1, 3)):
                pt = ('ref', r.choice(['Leaf', 'F', 'N', 'N', 'M', 'T', 'Str']))
                m = r.choice([(), ('mut',), ('into',), ('keep',), ('keep', 'mut'), ('keep', 'into'), ('mut',), ('keep', 'mut')])
                if pt[1] == 'Str':
                    m = tuple(x for x in m if x == 'keep')
                params.append(('p%d' % j, frozenset(m) | ({'mut'} if 'into' in m else set()), pt))
            ret = r.choice([None, None, 'N', 'F', 'Leaf', 'M', 'T', 'Str'])
            scope = {}
            for n, _, pt in params:
                self.decl(scope, n, 'ref', pt[1], 0)
            self.writable = {n for n, m, _ in params if 'mut' in m or 'into' in m}
            body = self.gen_stmts(scope, 0, dict(funcs), r.randint(1, 5), 1, True)
            if ret:
                sc = dict(scope)
                for st in body:
                    if st[0] == 'let':
                        pass
                ys = [x[1] for x in body if x[0] == 'lets' and x[2] == ret]
                ps = [n for n, _, pt in params if pt[1] == ret]
                c = r.random()
                if ys and c < 0.3:
                    e = ('addr', r.choice(ys))
                elif ps and c < 0.65:
                    e = ('var', r.choice(ps))
                else:
                    e = self.gen_ref(sc, ret, 0, dict(funcs))
                if ret == 'Str' and r.random() < 0.4:  # returned from inside a pool
                    body.append(('pool', [('ret', self.gen_ref(sc, ret, 1, dict(funcs)))]))
                else:
                    body.append(('ret', e))
            funcs['f%d' % i] = {'params': params, 'ret': ret, 'body': body}
        self.writable = set()
        main = self.gen_stmts({}, 0, funcs, r.randint(5, 11), 0)
        return {'funcs': funcs, 'main': main}


# ------------------------------------------------------------- enumerator
class Enum:
    """Bounded exhaustive generation, in two phases (the proof is compositional:
    bodies against their marks, calls against the callee's marks).
      functions: every body of up to B1 statements (and every final return) for every
                 signature of arity 1..A, kept when the checker accepts it alone
      mains:     every main of up to B2 statements that calls one library function
    Expressions are one level deep; the alphabet is built from what is in scope."""

    def __init__(self, arity=1, b1=2, b2=1, pool_len=1, per_sig=2, frac=1.0, seed=1, lib_pool_len=1,
                 pairs=('NN', 'FF', 'NL', 'FL'), types=None):
        self.pairs = pairs
        self.types = BASE if types is None else types  # the parameter types of the library
        # what bodies and mains make
        self.strs = self.types == STRS
        self.owns = self.types == OWNS
        self.dtypes = STRS if self.strs else OWNS if self.owns else BASE + ([t for t in types if t in COLLS] if types else [])
        self.arity, self.b1, self.b2, self.pool_len, self.per_sig = arity, b1, b2, pool_len, per_sig
        self.lib_pool_len = lib_pool_len
        self.frac, self.r = frac, random.Random(seed)

    def refs(self, scope, st, kinds=('ref',)):
        return [n for n, (kind, s_) in scope.items() if kind in kinds and s_ == st]

    def exprs(self, scope, st, k, libs, nil=False, calls=True):
        out = [('nil',)] if nil and st != 'Str' else []
        if st == 'Str':
            out += [('lit',), ('fresh',)]
        out += [('var', n) for n in self.refs(scope, st)]
        out += [('addr', n) for n in self.refs(scope, st, ('stack',))]
        for n, (kind, s_) in scope.items():
            if kind in ('ref', 'stack'):
                for f, t in ref_fields(s_):
                    if t == st:
                        out.append(('load', ('var', n), f))
                        if s_ in ALLCOLLS:
                            out.append(('load', ('var', n), 'e1'))  # c[1]
        if st != 'Str':
            out += [('new', st, f) for f in self.field_sets(scope, st)]
        if k >= 1:
            out += [('lift', ('var', n)) for n in self.refs(scope, st)]
        if calls:
            for name, g in libs.items():
                if g['ret'] == st:
                    cs = [('call', name, a) for a in self.arg_sets(scope, g)]
                    out += cs
                    if k >= 1:
                        out += [('lift', c) for c in cs]
        return out

    def field_sets(self, scope, st):
        opts = []
        for f, t in STRUCTS[st].items():
            if t == 'int':
                opts.append([(f, ('int', 0))])
            else:
                none = [('lit',), ('fresh',)] if t[1] == 'Str' else [('nil',)]
                opts.append([(f, x) for x in none] + [(f, ('var', n)) for n in self.refs(scope, t[1])])
        res = [[]]
        for o in opts:
            res = [a + [b] for a in res for b in o]
        return res

    def arg_sets(self, scope, g, loads=False):
        res = [[]]
        for pn, pm, pt in g['params']:
            if pt == 'int':
                o = [('int', 1)]
            else:
                if pt[1] == 'Str':
                    first = [('lit',), ('fresh',)]
                else:
                    first = [('nil',), ('new', pt[1], [(f, ('int', 0) if t == 'int' else (('lit',) if t[1] == 'Str' else ('nil',)))
                                                       for f, t in STRUCTS[pt[1]].items()])]
                o = first + [('var', n) for n in self.refs(scope, pt[1])] + \
                    [('addr', n) for n in self.refs(scope, pt[1], ('stack',))]
                if loads:  # x.f: a part of a variable, for K
                    o += [('load', ('var', n), f) for n, (kind, s_) in scope.items() if kind in ('ref', 'stack')
                          for f, t in ref_fields(s_) if t == pt[1]]
            res = [a + [b] for a in res for b in o]
        return res

    def paths(self, st):
        for f, t in ref_fields(st):
            yield [f], t
            if st in ALLCOLLS:
                yield ['e+'], t  # c.add(e)
            for f2, t2 in ref_fields(t):
                yield [f, f2], t2

    def stmts(self, scope, k, libs, n, depth):
        """all statement sequences of length 0..n; yields (statements, scope after)."""
        yield [], scope
        if n == 0:
            return
        for st, sc in self.first(scope, k, libs, depth):
            for rest, sc2 in self.stmts(sc, k, libs, n - 1, depth):
                yield [st] + rest, sc2

    def first(self, scope, k, libs, depth):
        idx = len(scope)
        for sname in self.dtypes:
            for e in self.exprs(scope, sname, k, libs):
                sc = dict(scope)
                sc['v%d' % idx] = ('ref', sname)
                yield ('let', 'v%d' % idx, e), sc
            if sname in ALLCOLLS or sname == 'Str':
                continue
            for f in self.field_sets(scope, sname):
                sc = dict(scope)
                sc['y%d' % idx] = ('stack', sname)
                yield ('lets', 'y%d' % idx, sname, f), sc
        for n, (kind, st) in list(scope.items()):
            if kind not in ('ref', 'stack'):
                continue
            for path, tgt in self.paths(st):
                for e in self.exprs(scope, tgt, k, libs, nil=True):
                    yield ('store', n, path, e), scope
        for n, (kind, st) in list(scope.items()):
            if kind == 'ref' and st == OWNER:
                for key in ('e', 'e1'):
                    yield ('del', n, key), scope  # c.del(i)
        for name, g in libs.items():
            for a in self.arg_sets(scope, g):
                yield ('expr', ('call', name, a)), scope
        if depth < 2:
            for body, _ in self.stmts(scope, k + 1, libs, self.lib_pool_len, depth + 1):
                if body:
                    yield ('pool', body), scope

    def signatures(self):
        """arity 1: every type; arity 2: the type pairs of self.pairs (N, F, L for Leaf);
        every combination of marks"""
        names = {'N': 'N', 'F': 'F', 'L': 'Leaf', 'M': 'M', 'S': 'Str', 'O': OWNER, 'Q': 'L_Str'}
        marks = [(), ('mut',), ('into',), ('keep',), ('keep', 'mut'), ('keep', 'into')]

        def fm(m):
            return frozenset(m) | ({'mut'} if 'into' in m else set())
        for t in self.types:
            for m in marks:
                if t != 'Str' or set(m) <= {'keep'}:
                    yield [('p0', fm(m), ('ref', t))]
        if self.arity >= 2:
            for pr in self.pairs:
                for m0 in marks:
                    for m1 in marks:
                        if (names[pr[0]] == 'Str' and not set(m0) <= {'keep'}) or (names[pr[1]] == 'Str' and not set(m1) <= {'keep'}):
                            continue  # a string takes keep only
                        yield [('p0', fm(m0), ('ref', names[pr[0]])), ('p1', fm(m1), ('ref', names[pr[1]]))]

    def library(self, mutate=None):
        """Accepted functions. For each signature all bodies are scanned; those the checker
        treats alike (same branches hit) are one; the per_sig richest are kept."""
        lib = {}
        for ps in self.signatures():
            if self.frac < 1 and self.r.random() > self.frac:
                continue
            scope = {n: ('ref', pt[1]) for n, _, pt in ps}
            best, writer = {}, None
            for body, sc in self.stmts(scope, 0, {}, self.b1, 1):
                g = {'params': ps, 'ret': None, 'body': body}
                ck = Checker({'funcs': {'f': g}, 'main': []}, mutate)
                try:
                    ck.program()
                except Refuse:
                    COV_REF.update(ck.hits)
                    continue
                except IllTyped:
                    continue
                COV_ACC.update(ck.hits)
                fp = tuple(sorted(set(ck.hits) | {'decl:stack:' + x[2] for x in body if x[0] == 'lets'}
                                  | {'writes:param' for x in body if x[0] == 'store' and x[1] in scope}))  # (a writer is kept)
                if fp not in best:
                    best[fp] = (body, sc)
                if writer is None and any(x[0] == 'store' and x[1] in scope for x in body):
                    writer = (body, sc)
            chosen, covered = [], set()
            for _ in range(self.per_sig):  # greedy cover of the branches, richest first
                if not best:
                    break
                fp = max(best, key=lambda f_: (len(set(f_) - covered), len(f_)))
                if chosen and not set(fp) - covered:
                    break
                covered |= set(fp)
                chosen.append(best.pop(fp))
            if writer is not None and not any(w[0] is writer[0] for w in chosen):  # one that writes through a parameter
                chosen.append(writer)
            for body, sc in chosen:
                lib['f%d' % len(lib)] = {'params': ps, 'ret': None, 'body': body}
                for ret in STRS if self.strs else ['Str'] if self.owns else BASE:
                    done = set()  # one accepted tail per kind of expression
                    tails = [(0, ('ret', e)) for e in self.exprs(sc, ret, 0, {}, calls=False)]
                    if ret == 'Str':  # and returned from inside a pool, which copies it
                        tails += [(1, ('pool', [('ret', e)])) for e in self.exprs(sc, ret, 1, {}, calls=False)]
                    for k, tail in tails:
                        e = tail[1][0][1] if k else tail[1]
                        if (k, e[0]) in done:
                            continue
                        g = {'params': ps, 'ret': ret, 'body': body + [tail]}
                        try:
                            Checker({'funcs': {'f': g}, 'main': []}, mutate).program()
                        except (Refuse, IllTyped):
                            continue
                        done.add((k, e[0]))
                        lib['f%d' % len(lib)] = g
        return lib

    def decls(self, scope, k):
        """declarations only: a value made here, with fields nil or a variable in scope"""
        idx = len(scope)
        for sname in self.dtypes:
            if sname == 'Str':
                for e in (('lit',), ('fresh',)):
                    sc = dict(scope)
                    sc['v%d' % idx] = ('ref', sname)
                    yield ('let', 'v%d' % idx, e), sc
                continue
            for f in self.field_sets(scope, sname):
                sc = dict(scope)
                sc['v%d' % idx] = ('ref', sname)
                yield ('let', 'v%d' % idx, ('new', sname, f)), sc
                if sname in ALLCOLLS:
                    continue
                sc = dict(scope)
                sc['y%d' % idx] = ('stack', sname)
                yield ('lets', 'y%d' % idx, sname, f), sc

    def decl_seqs(self, scope, k, n):
        yield [], scope
        if n:
            for st, sc in self.decls(scope, k):
                for rest, sc2 in self.decl_seqs(sc, k, n - 1):
                    yield [st] + rest, sc2

    def actions(self, scope, k, libs):
        for name, g in libs.items():
            for a in self.arg_sets(scope, g):
                yield ('expr', ('call', name, a))
            for st in (g['ret'],):
                if st:
                    for a in self.arg_sets(scope, g):
                        pass
        for n, (kind, st) in list(scope.items()):
            if kind in ('ref', 'stack'):
                for path, tgt in self.paths(st):
                    for e in self.exprs(scope, tgt, k, libs, nil=True):
                        yield ('store', n, path, e)
            if kind == 'ref' and st == OWNER:
                yield ('del', n, 'e1')

    def programs(self, lib):
        """scenarios: declarations (b2), then an action at the top or inside a pool that
        has declarations of its own (pool_len)"""
        for name, g in lib.items():
            libs = {name: g}
            for pre, sc in self.decl_seqs({}, 0, self.b2):
                for a in self.actions(sc, 0, libs):
                    yield {'funcs': libs, 'main': pre + [a]}
                for inner, sc2 in self.decl_seqs(sc, 1, self.pool_len):
                    for a in self.actions(sc2, 1, libs):
                        yield {'funcs': libs, 'main': pre + [('pool', inner + [a])]}


def chain_programs(e, lib, per=6):
    """a producer, then a consumer: main binds the result of a call (let x = f(..)) and gives it to
    another function. per producers and per consumers for each struct type, chosen to differ in what
    they return (a parameter, something made, a local) and in their marks."""
    def kind(g):
        last = g['body'][-1] if g['body'] else None
        return (last[1][0] if last and last[0] == 'ret' else None, tuple(sorted(g['params'][0][1])))
    prods, cons = {}, {}
    for name, g in lib.items():
        if g['ret']:
            prods.setdefault(g['ret'], {}).setdefault(kind(g), (name, g))
        for pn, pm, pt in g['params']:
            if pt != 'int' and ('mut' in pm or 'keep' in pm or 'into' in pm):
                cons.setdefault(pt[1], {}).setdefault((tuple(sorted(pm)), len(g['body'])), (name, g))
                break
    for t, pd in prods.items():
        P = sorted(pd.values(), key=lambda x: x[0])[:per * 2]
        C = sorted(cons.get(t, {}).values(), key=lambda x: x[0])[:per * 3]
        for pn, pg in P:
            for cn, cg in C:
                if pn == cn:
                    continue
                libs = {pn: pg, cn: cg}
                for pre, sc in e.decl_seqs({}, 0, e.b2):
                    for k in (0, 1):
                        for inner, sc2 in (e.decl_seqs(sc, 1, e.pool_len) if k else [([], sc)]):
                            for pargs in e.arg_sets(sc2, pg):
                                x = 'xc'
                                sc3 = dict(sc2)
                                sc3[x] = ('ref', t)
                                for cargs in e.arg_sets(sc3, cg):
                                    body = inner + [('let', x, ('call', pn, pargs)), ('expr', ('call', cn, cargs))]
                                    yield {'funcs': libs, 'main': pre + ([('pool', body)] if k else body)}


def hof_programs(e, lib, per=1):
    """function values: a library function g given, or bound, as a value of its own type, of a wider one
    (every mark added) or of a narrower one (none), and called through apply(f, args), through a local
    (let f T = g; f(args)) or through both. apply's parameters carry the marks of the type, or none.
    per functions for each kind of signature and result."""
    seen, pick = {}, []
    for name, g in lib.items():
        key = (tuple((tuple(sorted(pm)), pt) for _, pm, pt in g['params']), g['ret'])
        if seen.setdefault(key, 0) < per:
            seen[key] += 1
            pick.append((name, g))
    full = frozenset(['mut', 'keep', 'into'])
    for name, g in pick:
        own = fn_type(g)
        variants = {own,
                    ('fn', tuple((full if isref(pt) else pm, pt) for pm, pt in own[1]), own[2]),
                    ('fn', tuple((frozenset(), pt) for pm, pt in own[1]), own[2])}
        for phi in sorted(variants, key=str):
            for marked in (True, False):
                ps = [('p%d' % i, pm if marked else frozenset(), pt) for i, (pm, pt) in enumerate(phi[1])]
                call = ('call', 'f', [('var', pn) for pn, _, _ in ps])
                ap = {'params': [('f', frozenset(), phi)] + ps, 'ret': phi[2],
                      'body': [('ret', call) if phi[2] else ('expr', call)]}
                funcs = {name: g, 'apply': ap}
                pseudo = {'params': ps}
                for pre, sc in e.decl_seqs({}, 0, e.b2):
                    for k in (0, 1):
                        for inner, sc2 in (e.decl_seqs(sc, 1, e.pool_len) if k else [([], sc)]):
                            for args in e.arg_sets(sc2, pseudo):
                                shapes = [
                                    [('expr', ('call', 'apply', [('var', name)] + args))],
                                    [('let', 'f', ('var', name), phi), ('expr', ('call', 'f', args))],
                                    [('let', 'f', ('var', name), phi), ('expr', ('call', 'apply', [('var', 'f')] + args))],
                                ]
                                for body in shapes:
                                    body = inner + body
                                    yield {'funcs': funcs, 'main': pre + ([('pool', body)] if k else body)}


def task_programs(e, lib, per=2):
    """tasks (E5, CORE.md 3.13): a taskgroup with one spawn of a library function that returns nothing,
    the group at the top of main or inside a pool, the spawn at the group's level or inside a pool opened in it,
    the arguments from every level in scope"""
    seen, pick = {}, []
    for name, g in lib.items():
        if g['ret'] is not None:
            continue
        key = tuple((tuple(sorted(pm)), pt) for _, pm, pt in g['params'])
        if seen.setdefault(key, 0) < per:
            seen[key] += 1
            pick.append((name, g))
    for name, g in pick:
        libs = {name: g}
        for pre, sc in e.decl_seqs({}, 0, e.b2):
            for a in e.arg_sets(sc, g):  # (A) the group and the spawn at the top
                yield {'funcs': libs, 'main': pre + [('group', [('spawn', ('call', name, a))])]}
            for inner, sc2 in e.decl_seqs(sc, 1, e.pool_len):
                for a in e.arg_sets(sc2, g):
                    call = ('spawn', ('call', name, a))
                    yield {'funcs': libs, 'main': pre + [('group', [('pool', inner + [call])])]}  # (B) in a pool in the group
                    yield {'funcs': libs, 'main': pre + [('pool', inner + [('group', [call])])]}  # (C) the group in a pool


def par_programs(e, lib, per=2):
    """parallel (E7, CORE.md 3.14): a library function as the worker, itself or behind a wrapper that calls it
    (with its mark, without any, or through a taskgroup that spawns it), the shared argument from the scope at the top
    or in a pool"""
    seen, pick = {}, []
    for name, g in lib.items():
        if len(g['params']) != 1:
            continue  # (a worker has one parameter)
        key = tuple((tuple(sorted(pm)), pt) for _, pm, pt in g['params'])
        writes = any(x[0] == 'store' and x[1] == g['params'][0][0] for x in g['body'])  # one that writes, one that does not
        if seen.setdefault((key, writes), 0) < max(1, per // 2):
            seen[(key, writes)] += 1
            pick.append((name, g))
    for name, g in pick:
        pn, pm, pt = g['params'][0]
        call = ('call', name, [('var', 'p0')])
        shapes = [(name, {name: g})]
        for tag, marks_, body in (('same', pm, [('expr', call)]), ('bare', frozenset(), [('expr', call)]),
                                  ('spawn', pm, [('group', [('spawn', call)])] if g['ret'] is None else None)):
            if body is not None:
                w = 'w_' + tag
                shapes.append((w, {name: g, w: {'params': [('p0', marks_, pt)], 'ret': None, 'body': body}}))
        for worker, funcs in shapes:
            for pre, sc in e.decl_seqs({}, 0, e.b2):
                for a in e.arg_sets(sc, {'params': [g['params'][0]]}):
                    yield {'funcs': funcs, 'main': pre + [('par', ('call', worker, a))]}
                for inner, sc2 in e.decl_seqs(sc, 1, e.pool_len):
                    for a in e.arg_sets(sc2, {'params': [g['params'][0]]}):
                        yield {'funcs': funcs, 'main': pre + [('pool', inner + [('par', ('call', worker, a))])]}


def k_programs(e):
    """K at a call (E8, CORE.md 3.15): functions of two reference parameters that do nothing, with and without mut,
    and mains that make two or three values, some holding others, and call one with names, parts of names and
    literals, at the top or in a pool"""
    pairs = [('N', 'N'), ('N', 'Leaf'), ('Leaf', 'Leaf'), ('F', 'Leaf'), ('M', 'N')]
    lib = {}
    for a, b in pairs:
        for m0 in (frozenset(), frozenset({'mut'})):
            for m1 in (frozenset(), frozenset({'mut'})):
                lib['k%d' % len(lib)] = {'params': [('p0', m0, ('ref', a)), ('p1', m1, ('ref', b))], 'ret': None, 'body': []}
    for name, g in lib.items():
        libs = {name: g}
        for pre, sc in e.decl_seqs({}, 0, e.b2):
            for a in e.arg_sets(sc, g, loads=True):
                yield {'funcs': libs, 'main': pre + [('expr', ('call', name, a))]}
            for inner, sc2 in e.decl_seqs(sc, 1, 1):
                for a in e.arg_sets(sc2, g, loads=True):
                    yield {'funcs': libs, 'main': pre + [('pool', inner + [('expr', ('call', name, a))])]}


def loop_programs(e, lib, per=2):
    """a loop over a collection (E8 step 2, CORE.md 3.16): the mains of the collection phase with one action in the body of
    `for p in c`, an action being a call of a library function, an add or a store, with the element p in scope"""
    seen, pick = {}, []
    for name, g in lib.items():
        key = tuple((tuple(sorted(pm)), pt) for _, pm, pt in g['params'])
        if seen.setdefault(key, 0) < per:
            seen[key] += 1
            pick.append((name, g))
    for name, g in pick:
        libs = {name: g}
        for pre, sc in e.decl_seqs({}, 0, e.b2):
            for cv, (kind, st) in sc.items():
                if st not in COLLS or kind != 'ref':
                    continue
                sc2 = dict(sc)
                sc2['q'] = ('ref', STRUCTS[st]['e'][1])
                for a in e.actions(sc2, 0, libs):
                    yield {'funcs': libs, 'main': pre + [('for', 'q', cv, [a])]}
                for inner, sc3 in e.decl_seqs(sc2, 1, 1):
                    for a in e.actions(sc3, 1, libs):
                        yield {'funcs': libs, 'main': pre + [('pool', [('for', 'q', cv, inner + [a])])]}


def view_programs(e, lib, per=2):
    """a view of a list (E8 step 3, CORE.md 3.17): `let v = view(c)`, one action (a call of a library function, an add, a store),
    and one use of the view (a read, or a write of an element), in either order, at the top or in a pool"""
    seen, pick = {}, []
    for name, g in lib.items():
        key = tuple((tuple(sorted(pm)), pt) for _, pm, pt in g['params'])
        if seen.setdefault(key, 0) < per:
            seen[key] += 1
            pick.append((name, g))
    for name, g in pick:
        libs = {name: g}
        for pre, sc in e.decl_seqs({}, 0, e.b2):
            for cv, (kind, st) in sc.items():
                if st[:2] != 'L_' or kind != 'ref':
                    continue
                elem = STRUCTS[st]['e'][1]
                uses = [('let', 'z', ('load', ('var', 'v'), 'e'))]
                for x in e.exprs(sc, elem, 0, {}, nil=True, calls=False):
                    uses.append(('store', 'v', ['e'], x))
                for a in e.actions(sc, 0, libs):
                    for order in (0, 1):
                        for u in uses:
                            seq = [('let', 'v', ('view', cv))] + ([a, u] if order == 0 else [u, a])
                            yield {'funcs': libs, 'main': pre + seq}
                            yield {'funcs': libs, 'main': pre + [('pool', seq)]}


def var_programs(e, pairs=3000, mutate=None):
    """reassignment (E9, CORE.md 3.18). (A) functions of two N parameters, every pair of marks, with a var
    and a loop of two actions on it (a store through it or of it, an assignment to it or from it, a call with
    it, a pool that assigns it), each accepted one called with two values at the top and with a third in a pool.
    (B) mains with a var around a pool or a loop. `pairs` bounds how many action pairs are tried per
    initialiser (all of them by default)."""
    nil_n = [('g', ('nil',)), ('l', ('nil',)), ('x', ('int', 0))]
    new = ('new', 'N', nil_n)

    def v(n):
        return ('var', n)

    def call(f, *a):
        return ('expr', ('call', f, [v(x) if isinstance(x, str) else x for x in a]))
    put = {'params': [('o', frozenset({'mut'}), ('ref', 'N')), ('n', frozenset({'keep'}), ('ref', 'N'))],
           'ret': None, 'body': [('store', 'o', ['g'], v('n'))]}

    def acts(a, b):
        return [('store', 'x', ['g'], v(a)), ('store', 'x', ['g'], v(b)), ('store', 'x', ['g'], new),
                ('store', a, ['g'], v('x')), ('store', b, ['g'], v('x')),
                ('set', 'x', v(a)), ('set', 'x', v(b)), ('set', 'x', new), ('set', 'x', ('load', v('x'), 'g')),
                ('pool', [('set', 'x', new)]), ('pool', [('set', 'x', ('lift', new))]),
                ('pool', [('let', 'c', new), ('store', 'x', ['g'], v('c'))]),
                call('put', 'x', a), call('put', a, 'x'), call('put', 'x', new),
                ('decl', 'z', v('x')), ('if', 1, [('set', 'x', v(b))], [])]
    marks = [frozenset(), frozenset({'mut'}), frozenset({'mut', 'into'}), frozenset({'keep'}),
             frozenset({'keep', 'mut'}), frozenset({'keep', 'mut', 'into'})]
    A = acts('p0', 'p1')
    combos = [(a, b) for a in A for b in A][:pairs]
    n = 0
    for e0 in (v('p0'), v('p1'), new):
        for a, b in combos:
            if a[0] == 'decl':
                if b[0] == 'decl':
                    continue
                b2 = ('store', 'z', ['g'], v('p1'))
                body = [('decl', 'x', e0), ('loop', [a, b2, b])]
            else:
                body = [('decl', 'x', e0), ('loop', [a, b])]
            for m0 in marks:
                for m1 in marks:
                    g = {'params': [('p0', m0, ('ref', 'N')), ('p1', m1, ('ref', 'N'))], 'ret': None, 'body': body}
                    funcs = {'f': g, 'put': put}
                    try:
                        Checker({'funcs': funcs, 'main': []}, mutate).program()
                    except (Refuse, IllTyped):
                        continue
                    n += 1
                    pre = [('let', 'a', new), ('let', 'b', new)]
                    for x, y in (('a', 'b'), ('b', 'a')):
                        yield {'funcs': funcs, 'main': pre + [call('f', x, y)]}
                    for x, y in (('a', 'c'), ('c', 'a'), ('c', 'c2'), ('c', new), (new, 'a')):
                        inner = [('let', 'c', new), ('let', 'c2', new)]
                        yield {'funcs': funcs, 'main': pre + [('pool', inner + [call('f', x, y)])]}
    M = [('set', 'x', new), ('set', 'x', v('a')), ('set', 'x', v('c')), ('set', 'x', ('lift', new)),
         ('set', 'x', ('load', v('x'), 'g')), ('store', 'x', ['g'], v('c')), ('store', 'x', ['g'], v('a')),
         ('store', 'a', ['g'], v('x')), ('store', 'c', ['g'], v('x')), call('put', 'x', 'c'), call('put', 'c', 'x'),
         call('put', 'a', 'x'), call('put', 'x', new), ('pool', [('set', 'x', new)]),
         ('let', 'z', ('load', v('x'), 'g'))]
    funcs = {'put': put}
    for init in (new, v('a')):
        head = [('let', 'a', new), ('decl', 'x', init)]
        for a in M:
            for b in M:
                if a[0] == 'let' and b[0] == 'let':
                    continue
                for inner in ([a, b], [('loop', [a, b])], [('if', 0, [a], [b])]):
                    yield {'funcs': funcs, 'main': head + [('pool', [('let', 'c', new)] + inner)]}
                    # the var declared inside the pool, given older memory
                    yield {'funcs': funcs, 'main': [('let', 'a', new), ('pool', [('let', 'c', new), ('decl', 'x', init)] + inner)]}


def probes():
    """the few programs the bounded search cannot make with its alphabet (a return or a lift whose
    refusal needs a pool in the library body): one for each branch it would never reach"""
    texts = [
        'fn f() &N {\n pool {\n let a = new N{}\n return a\n }\n return new N{}\n}\nfn main() {\n f()\n}',
        'fn main() {\n let a = new N{}\n let b = lift(a)\n}',
        'fn main() {\n let a = new N{}\n pool {\n let b = lift(a)\n }\n}',
        'fn f() &N {\n let a = new N{}\n pool {\n let b = new N{}\n let c = lift(b)\n return c\n }\n}\nfn main() {\n f()\n}',
    ]
    for t in texts:
        yield Parser(t).program()


def default_jobs():
    """processes the search is split over: JOBS, else the processors, at most 8"""
    return int(os.environ.get('JOBS') or 0) or min(8, os.cpu_count() or 1)


def shard(programs, mutate, w, jobs, first_only):
    """the verdicts of programs w, w + jobs, ... of the search. -> (counts, branches hit by those, branches
    hit while generating (the same in every shard), (index, detail, program) of the first fault or None)"""
    cnt, acc, ref, first = collections.Counter(), collections.Counter(), collections.Counter(), None
    gen_acc, gen_ref = COV_ACC.copy(), COV_REF.copy()
    for i, prog in enumerate(programs()):
        if i % jobs != w:
            continue
        v, d = verdict(prog, mutate, acc, ref)
        cnt[v] += 1
        if v == 'FAULT' and first is None:
            first = (i, d, prog)
            if first_only:
                break
    return cnt, acc, ref, (COV_ACC - gen_acc, COV_REF - gen_ref), first


_SEARCH = None  # what the forked workers search (generators don't pickle)


def _worker(w):
    return shard(*_SEARCH[:2], w, *_SEARCH[2:])


def search(programs, mutate, jobs, first_only):
    """all the shards, merged: the same counts, coverage and first fault for every number of jobs"""
    global _SEARCH
    if jobs == 1:
        parts = [shard(programs, mutate, 0, 1, first_only)]
    else:
        import concurrent.futures
        import multiprocessing
        _SEARCH = (programs, mutate, jobs, first_only)
        sys.stdout.flush()
        # (a worker that dies raises BrokenProcessPool here; multiprocessing.Pool would wait for ever)
        with concurrent.futures.ProcessPoolExecutor(jobs, mp_context=multiprocessing.get_context('fork')) as ex:
            parts = list(ex.map(_worker, range(jobs)))
        # what generating hit is in each worker's counters, not here: once
        COV_ACC.update(parts[0][3][0])
        COV_REF.update(parts[0][3][1])
    cnt = collections.Counter()
    for c, acc, ref, _, _ in parts:
        cnt.update(c)
        COV_ACC.update(acc)
        COV_REF.update(ref)
    faults = [p[4] for p in parts if p[4]]
    return cnt, min(faults, key=lambda f: f[0])[1:] if faults else None


def enum_run(args, mutate=None, covf=False, showf=False, first_only=False, jobs=0):
    e = Enum(**args)
    lib = e.library(mutate)
    # collections (E4): the same search with a list or a map of pointers as the parameter and in the mains
    ec = Enum(**dict(args, arity=1, types=COLLS))
    libc = ec.library(mutate)
    lib = dict(lib)
    # strings (3.19): the same search with a string and a struct that holds one, calls and tasks
    es = Enum(**dict(args, arity=1, types=STRS))
    libs = es.library(mutate)
    # owners (3.20): a map of strings, which copies, against a list of strings, which does not
    eo = Enum(**dict(args, arity=2, types=OWNS, pairs=('OS', 'QS')))
    libo = eo.library(mutate)
    import itertools

    def programs():
        return itertools.chain(e.programs(lib), chain_programs(e, lib), hof_programs(e, lib), probes(),
                               es.programs(libs), chain_programs(es, libs), task_programs(es, libs),
                               eo.programs(libo), chain_programs(eo, libo),
                               ec.programs(libc), chain_programs(ec, libc), task_programs(e, lib),
                               par_programs(e, lib), par_programs(ec, libc), k_programs(Enum(b2=2)),
                               loop_programs(ec, libc), view_programs(ec, libc),
                               var_programs(e, mutate=mutate))

    # kill table: asks only whether a program faults, and stops at the first: one process
    cnt, first = search(programs, mutate, 1 if first_only else jobs or default_jobs(), first_only)
    acc = cnt['ok'] + cnt['panic'] + cnt['FAULT'] + cnt['K2']
    print('%s: library %d functions (strings: %d); %d programs: accepted %d (ok %d, panic %d, FAULT %d, K2 %d), refused %d' % (
        'mutate=' + mutate if mutate else 'enum', len(lib), len(libs) + len(libo), sum(cnt.values()), acc, cnt['ok'],
        cnt['panic'], cnt['FAULT'], cnt['K2'], cnt['refused']))
    if covf:
        coverage()
    if first and (showf or not mutate):
        print('first fault: %s' % first[0])
        print(show(first[1]))
    return cnt['FAULT']


def kill_table(args, showf=False):
    """every mutation must be killed by the enumeration alone. The unmutated model must be free of faults
    first: with a fault of its own every mutation would look killed"""
    if enum_run(args):
        sys.exit('kill table: the unmutated model faults: fix that first')
    survivors = []
    for m in MUTATIONS:
        COV_ACC.clear()
        COV_REF.clear()
        f = enum_run(args, m, first_only=True)
        if not f:
            survivors.append(m + (' (expected: redundant)' if m in REDUNDANT else ' (expected: case only)' if m in CASE_ONLY else ''))
    print('kill table: %d of %d mutations killed by enumeration alone%s' % (
        len(MUTATIONS) - len(survivors), len(MUTATIONS),
        '; survivors: ' + ', '.join(survivors) if survivors else ''))
    return [m for m in survivors if '(expected' not in m]


# ----------------------------------------------------------------- output
def show_type(pt, ms=frozenset()):
    order = {'keep': 0, 'into': 1, 'mut': 2}
    m = ' '.join(sorted(ms, key=order.get)) + ' ' if ms else ''
    if pt == 'int':
        return m + 'int'
    if pt[0] == 'fn':
        return m + 'fn(%s)%s' % (', '.join(show_type(t, pm) for pm, t in pt[1]), show_ret(pt[2]))
    return m + ('str' if pt[1] == 'Str' else '&' + pt[1])


def show_ret(s):
    return '' if not s else ' str' if s == 'Str' else ' &' + s


def show_expr(e):
    t = e[0]
    if t == 'int':
        return str(e[1])
    if t == 'nil':
        return 'nil'
    if t == 'lit':
        return '"s"'
    if t == 'fresh':
        return 'fresh()'
    if t == 'var':
        return e[1]
    if t == 'addr':
        return '&' + e[1]
    if t == 'view':
        return 'view(%s)' % e[1]
    if t == 'load':
        if re.fullmatch(r'e\d+', e[2]):
            return '%s[%s]' % (show_expr(e[1]), e[2][1:])
        return show_expr(e[1]) + '.' + e[2]
    if t == 'new':
        return 'new %s{%s}' % (e[1], ', '.join('%s=%s' % (f, show_expr(x)) for f, x in e[2]))
    if t == 'lift':
        return 'lift(%s)' % show_expr(e[1])
    return '%s(%s)' % (e[1], ', '.join(show_expr(a) for a in e[2]))


def show_stmts(body, ind):
    out = []
    p = '    ' * ind
    for s in body:
        t = s[0]
        if t == 'let':
            out.append('%slet %s%s = %s' % (p, s[1], ' ' + show_type(s[3]) if len(s) > 3 else '', show_expr(s[2])))
        elif t == 'decl':
            out.append('%svar %s = %s' % (p, s[1], show_expr(s[2])))
        elif t == 'set':
            out.append('%s%s = %s' % (p, s[1], show_expr(s[2])))
        elif t == 'loop':
            out.append(p + 'loop {')
            out.extend(show_stmts(s[1], ind + 1))
            out.append(p + '}')
        elif t == 'if':
            out.append('%sif %d {' % (p, s[1]))
            out.extend(show_stmts(s[2], ind + 1))
            out.append(p + '} else {')
            out.extend(show_stmts(s[3], ind + 1))
            out.append(p + '}')
        elif t == 'lets':
            out.append('%slet %s = %s{%s}' % (p, s[1], s[2], ', '.join('%s=%s' % (f, show_expr(x)) for f, x in s[3])))
        elif t == 'del':
            out.append('%s%s.del(%s)' % (p, s[1], 0 if s[2] == 'e' else s[2][1:]))
        elif t == 'store' and s[2] == ['e+']:
            out.append('%s%s.add(%s)' % (p, s[1], show_expr(s[3])))
        elif t == 'store':
            out.append('%s%s.%s = %s' % (p, s[1], '.'.join(s[2]), show_expr(s[3])))
        elif t == 'pool':
            out.append(p + 'pool {')
            out.extend(show_stmts(s[1], ind + 1))
            out.append(p + '}')
        elif t == 'group':
            out.append(p + 'taskgroup {')
            out.extend(show_stmts(s[1], ind + 1))
            out.append(p + '}')
        elif t == 'spawn':
            out.append('%sspawn %s' % (p, show_expr(s[1])))
        elif t == 'par':
            out.append('%sparallel %s' % (p, show_expr(s[1])))
        elif t == 'for':
            out.append('%sfor %s in %s {' % (p, s[1], s[2]))
            out.extend(show_stmts(s[3], ind + 1))
            out.append(p + '}')
        elif t == 'ret':
            out.append('%sreturn %s' % (p, show_expr(s[1])))
        else:
            out.append(p + show_expr(s[1]))
    return out


def show(prog):
    out = []
    for n, g in prog['funcs'].items():
        order = {'keep': 0, 'into': 1, 'mut': 2}
        ps = ', '.join('%s%s %s' % (' '.join(sorted(m, key=order.get)) + ' ' if m else '', pn,
                                    show_type(pt)) for pn, m, pt in g['params'])
        out.append('fn %s(%s)%s {' % (n, ps, show_ret(g['ret'])))
        out.extend(show_stmts(g['body'], 1))
        out.append('}')
    out.append('fn main() {')
    out.extend(show_stmts(prog['main'], 1))
    out.append('}')
    return '\n'.join(out)


# ----------------------------------------------------------------- parser
def tokens(text):
    out, i = [], 0
    while i < len(text):
        c = text[i]
        if c == '#':
            while i < len(text) and text[i] != '\n':
                i += 1
        elif c.isspace():
            i += 1
        elif c == '"':  # a string literal: no escapes, its bytes do not matter
            j = text.find('"', i + 1)
            if j < 0:
                raise IllTyped('parse: unterminated string')
            out.append(text[i:j + 1])
            i = j + 1
        elif c.isalnum() or c == '_':
            j = i
            while j < len(text) and (text[j].isalnum() or text[j] == '_'):
                j += 1
            out.append(text[i:j])
            i = j
        else:
            out.append(c)
            i += 1
    return out


class Parser:
    def __init__(self, text):
        self.t, self.i = tokens(text), 0

    def peek(self, n=0):
        return self.t[self.i + n] if self.i + n < len(self.t) else None

    def eat(self, x=None):
        v = self.peek()
        if v is None or (x is not None and v != x):
            raise IllTyped('parse: expected %s, got %s' % (x, v))
        self.i += 1
        return v

    def program(self):
        funcs, main = {}, []
        while self.peek() is not None:
            self.eat('fn')
            name = self.eat()
            self.eat('(')
            params = []
            while self.peek() != ')':
                marks = set()
                while self.peek() in ('mut', 'into', 'keep'):
                    marks.add(self.eat())
                if 'into' in marks:
                    marks.add('mut')
                pn = self.eat()
                pt = self.ptype()
                params.append((pn, frozenset(marks), pt))
                if self.peek() == ',':
                    self.eat()
            self.eat(')')
            ret = self.rtype()
            self.eat('{')
            body = self.stmts()
            self.eat('}')
            if name == 'main':
                main = body
            else:
                funcs[name] = {'params': params, 'ret': ret, 'body': body}
        return {'funcs': funcs, 'main': main}

    def rtype(self):
        """a result, if there is one: &S | str"""
        if self.peek() == '&':
            self.eat()
            return self.eat()
        if self.peek() == 'str':
            self.eat()
            return 'Str'
        return None

    def ptype(self):
        """int | str | &S | fn(marks type, ...) [&S | str]"""
        if self.peek() == 'int':
            self.eat()
            return 'int'
        if self.peek() == 'str':
            self.eat()
            return ('ref', 'Str')
        if self.peek() == 'fn':
            self.eat()
            self.eat('(')
            sig = []
            while self.peek() != ')':
                marks = set()
                while self.peek() in ('mut', 'into', 'keep'):
                    marks.add(self.eat())
                if 'into' in marks:
                    marks.add('mut')
                sig.append((frozenset(marks), self.ptype()))
                if self.peek() == ',':
                    self.eat()
            self.eat(')')
            return ('fn', tuple(sig), self.rtype())
        self.eat('&')
        return ('ref', self.eat())

    def stmts(self):
        out = []
        while self.peek() not in ('}', None):
            out.append(self.stmt())
        return out

    def fields(self, s):
        self.eat('{')
        d = {}
        while self.peek() != '}':
            f = self.eat()
            self.eat('=')
            d[f] = self.expr()
            if self.peek() == ',':
                self.eat()
        self.eat('}')
        return [(f, d.get(f, ('int', 0) if t == 'int' else ('lit',) if t[1] == 'Str' else ('nil',)))
                for f, t in STRUCTS[s].items()]

    def block(self):
        self.eat('{')
        b = self.stmts()
        self.eat('}')
        return b

    def stmt(self):
        v = self.peek()
        if v == 'var':
            self.eat()
            x = self.eat()
            self.eat('=')
            return ('decl', x, self.expr())
        if v == 'loop':
            self.eat()
            return ('loop', self.block())
        if v == 'if':
            self.eat()
            c = int(self.eat())
            a = self.block()
            b = []
            if self.peek() == 'else':
                self.eat()
                b = self.block()
            return ('if', c, a, b)
        if v == 'let':
            self.eat()
            x = self.eat()
            ann = self.ptype() if self.peek() == 'fn' else None  # let f fn(..) = g: g taken as that type
            self.eat('=')
            if ann:
                return ('let', x, self.expr(), ann)
            if self.peek() in STRUCTS and self.peek(1) == '{':
                sname = self.eat()
                return ('lets', x, sname, self.fields(sname))
            return ('let', x, self.expr())
        if v == 'pool':
            self.eat()
            self.eat('{')
            b = self.stmts()
            self.eat('}')
            return ('pool', b)
        if v == 'taskgroup':
            self.eat()
            self.eat('{')
            b = self.stmts()
            self.eat('}')
            return ('group', b)
        if v == 'spawn':
            self.eat()
            return ('spawn', self.expr())
        if v == 'parallel':
            self.eat()
            return ('par', self.expr())
        if v == 'for':
            self.eat()
            pn = self.eat()
            self.eat('in')
            cn = self.eat()
            self.eat('{')
            b = self.stmts()
            self.eat('}')
            return ('for', pn, cn, b)
        if v == 'return':
            self.eat()
            return ('ret', self.expr())
        if self.peek(1) == '.' and self.peek(2) == 'add' and self.peek(3) == '(':  # c.add(e): append
            c = self.eat()
            self.eat('.')
            self.eat('add')
            self.eat('(')
            e = self.expr()
            self.eat(')')
            return ('store', c, ['e+'], e)
        if self.peek(1) == '.' and self.peek(2) == 'del' and self.peek(3) == '(':  # c.del(i): remove element i
            c = self.eat()
            self.eat('.')
            self.eat('del')
            self.eat('(')
            i = int(self.eat())
            self.eat(')')
            return ('del', c, 'e' if i == 0 else 'e%d' % i)
        e = self.expr()
        if self.peek() == '=':
            self.eat()
            path = []
            while e[0] == 'load':
                path.insert(0, e[2])
                e = e[1]
            if e[0] != 'var':
                raise IllTyped('parse: bad place')
            if not path:
                return ('set', e[1], self.expr())
            return ('store', e[1], path, self.expr())
        return ('expr', e)

    def expr(self):
        v = self.eat()
        if v.isdigit():
            e = ('int', int(v))
        elif v == 'nil':
            e = ('nil',)
        elif v.startswith('"'):
            e = ('lit',)
        elif v == 'fresh' and self.peek() == '(':
            self.eat('(')
            self.eat(')')
            e = ('fresh',)
        elif v == 'view' and self.peek() == '(':
            self.eat('(')
            e = ('view', self.eat())
            self.eat(')')
        elif v == '&':
            e = ('addr', self.eat())
        elif v == 'new':
            sname = self.eat()
            e = ('new', sname, self.fields(sname))
        elif v == 'lift':
            self.eat('(')
            e = ('lift', self.expr())
            self.eat(')')
        elif self.peek() == '(':
            self.eat('(')
            args = []
            while self.peek() != ')':
                args.append(self.expr())
                if self.peek() == ',':
                    self.eat()
            self.eat(')')
            e = ('call', v, args)
        else:
            e = ('var', v)
        while self.peek() in ('.', '['):
            if self.eat() == '[':  # c[i]: element i of a collection
                i = int(self.eat())
                self.eat(']')
                e = ('load', e, 'e' if i == 0 else 'e%d' % i)
            else:
                e = ('load', e, self.eat())
        return e


def verdict(prog, mutate=None, acc=COV_ACC, ref=COV_REF):
    ck = Checker(prog, mutate)
    try:
        ck.program()
    except Refuse as e:
        ref.update(ck.hits)
        return 'refused', str(e)
    except IllTyped as e:
        return 'illtyped', str(e)
    acc.update(ck.hits)
    try:
        Machine(prog, mutate, ck.ann, ck.call_ann, ck.call_sig, ck.call_paths, ck.store_paths, ck.loop_paths, ck.view_paths).run()
    except Panic as e:
        return 'panic', str(e)
    except KFault as e:
        return ('FAULT' if e.same else 'K2'), str(e)
    except Fault as e:
        return 'FAULT', str(e)
    return 'ok', ''


def cases(dirpath):
    """tests/core/cases/*.core: '# expect: V' and '# fault-under: M[,M]'.
    Every mutation must be shown by some case faulting under it."""
    import glob
    bad, shown = 0, set()
    for f in sorted(glob.glob(dirpath + '/*.core')):
        text = open(f).read()
        exp, fu, ru = 'ok', [], []
        for ln in text.splitlines():
            if ln.startswith('# expect:'):
                exp = ln.split(':', 1)[1].strip()
            if ln.startswith('# refused-under:'):
                ru = [m.strip() for m in ln.split(':', 1)[1].split(',') if m.strip()]
            if ln.startswith('# fault-under:'):
                fu = [m.strip() for m in ln.split(':', 1)[1].split(',') if m.strip()]
        try:
            prog = Parser(text).program()
        except IllTyped as e:
            print('FAIL %s: %s' % (f, e))
            bad += 1
            continue
        v, d = verdict(prog)
        if v != exp:
            print('FAIL %s: model says %s (%s), expected %s' % (f, v, d, exp))
            bad += 1
        for m in ru:
            v2, d2 = verdict(prog, m)
            if v2 != 'refused':
                print('FAIL %s: under %s it is %s (%s), expected refused' % (f, m, v2, d2))
                bad += 1
            else:
                shown.add(m)
        for m in fu:
            v2, d2 = verdict(prog, m)
            if v2 != 'FAULT':
                print('FAIL %s: under %s it is %s (%s), expected FAULT' % (f, m, v2, d2))
                bad += 1
            else:
                shown.add(m)
    for m in MUTATIONS:
        if m not in shown and m not in REDUNDANT:
            print('FAIL: no case shows that %s is needed' % m)
            bad += 1
    print('cases: %d failed' % bad if bad else 'cases: ok (every rule shown needed)')
    return bad


def one(seed, mutate=None):
    """-> (verdict, detail, prog): refused | illtyped | ok | panic | FAULT"""
    prog = Gen(seed).program()
    v, d = verdict(prog, mutate)
    return v, d, prog


def coverage():
    print('coverage: branch, accepted programs, refused programs')
    for b in BRANCHES:
        a, r = COV_ACC.get(b, 0), COV_REF.get(b, 0)
        print('  %-22s %8d %8d%s' % (b, a, r, '' if a or r else '   NEVER REACHED'))


def fuzz(n, first, mutate, showf, covf=False):
    cnt = {}
    first_fault = None
    for seed in range(first, first + n):
        v, d, prog = one(seed, mutate)
        cnt[v] = cnt.get(v, 0) + 1
        if v == 'FAULT' and first_fault is None:
            first_fault = (seed, d, prog)
    acc = cnt.get('ok', 0) + cnt.get('panic', 0) + cnt.get('FAULT', 0)
    print('%s: %d programs: accepted %d (ok %d, panic %d, FAULT %d), refused %d, ill-typed %d' % (
        'mutate=' + mutate if mutate else 'model', n, acc, cnt.get('ok', 0), cnt.get('panic', 0),
        cnt.get('FAULT', 0), cnt.get('refused', 0), cnt.get('illtyped', 0)))
    if covf:
        coverage()
    if first_fault and (showf or not mutate):
        print('first fault: seed %d: %s' % first_fault[:2])
        print(show(first_fault[2]))
    return cnt.get('FAULT', 0)


def main(argv):
    if len(argv) < 2:
        print(__doc__)
        return 2
    if argv[1] == 'mutations':
        for k, v in MUTATIONS.items():
            print('%-12s %s' % (k, v))
        return 0
    if argv[1] == 'cases':
        return 1 if cases(argv[2] if len(argv) > 2 else 'tests/core/cases') else 0
    if argv[1] == 'enum':
        args, mut, covf, kt, showf, jobs = {}, None, False, False, False, 0
        a = argv[2:]
        while a:
            o = a.pop(0)
            if o in ('--arity', '--b1', '--b2', '--pool-len', '--per-sig', '--lib-pool-len'):
                args[o[2:].replace('-', '_')] = int(a.pop(0))
            elif o == '--frac':
                args['frac'] = float(a.pop(0))
            elif o == '--pairs':
                args['pairs'] = tuple(a.pop(0).split(','))
            elif o == '--mutate':
                mut = a.pop(0)
            elif o == '--cov':
                covf = True
            elif o == '--kill-table':
                kt = True
            elif o == '--jobs':
                jobs = int(a.pop(0))
            elif o == '--show':
                showf = True
            else:
                print('unknown option', o)
                return 2
        if kt:
            return 1 if kill_table(args) else 0
        f = enum_run(args, mut, covf, showf, jobs=jobs)
        return (0 if f else 1) if mut else (1 if f else 0)
    if argv[1] != 'fuzz':
        print(__doc__)
        return 2
    n, first, mut, showf, covf = 2000, 1, None, False, False
    a = argv[2:]
    while a:
        o = a.pop(0)
        if o == '--n':
            n = int(a.pop(0))
        elif o == '--from':
            first = int(a.pop(0))
        elif o == '--mutate':
            mut = a.pop(0)
            if mut not in MUTATIONS:
                print('unknown mutation', mut)
                return 2
        elif o == '--show':
            showf = True
        elif o == '--cov':
            covf = True
        else:
            print('unknown option', o)
            return 2
    f = fuzz(n, first, mut, showf, covf)
    if mut:
        if f == 0:
            print('NOT NEEDED: no program of the generator needs this rule')
            return 1
        return 0
    return 1 if f else 0


if __name__ == '__main__':
    sys.exit(main(sys.argv))
