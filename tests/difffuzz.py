#!/usr/bin/env python3
"""usage: tests/difffuzz.py SEED > prog.gx

A random G program for differential testing (tests/difffuzz.sh): integer
arithmetic of every width (mostly wrapping +% -% *% and T%(x); now and then
checked + - * and T(x), whose overflow panics the same in every build;
checked / % << >> kept in range), conversions, if expressions, short-circuit conditions, compound assignments
and element stores whose operands call tick(), which folds each call into
st.log, so the order calls run in is part of the output. Every compiler
must print the same thing for it.
"""
import random
import sys

TYPES = {"i8": 8, "i16": 16, "i32": 32, "int": 64, "u8": 8, "u16": 16, "u32": 32, "u64": 64}
SIGNED = {"i8", "i16", "i32", "int"}
ALL = list(TYPES) + ["f64"]  # f64: + - * /, from integers (to them panics out of range)


class Gen:
    def __init__(self, seed):
        self.r = random.Random(seed)
        self.vars = []  # (name, type)
        self.n = 0
        self.out = []
        self.depth = 0

    def name(self, p):
        self.n += 1
        return "%s%d" % (p, self.n)

    def lit(self, t):
        if t == "f64":
            v = self.r.choice(["0.0", "1.0", "-2.5", "0.1", "1e300", "-3e-310", "%.17g" % self.r.uniform(-1e6, 1e6)])
            return "(%s)" % v if v.startswith("-") else v  # not --x
        bits = TYPES[t]
        r = self.r
        if t in SIGNED:
            lim = 2 ** (min(bits, 63) - 1)
            v = r.choice([0, 1, -1, 2, 7, -8, lim - 1, -lim, r.randrange(-lim, lim)])
        else:
            lim = 2 ** min(bits, 63)
            v = r.choice([0, 1, 2, 255, lim - 1, r.randrange(0, lim)])
        if v < 0:
            return "%s(%d)" % (t, v)
        return "%s(%d)" % (t, v)

    def var_of(self, t):
        vs = [v for v, vt in self.vars if vt == t]
        return self.r.choice(vs) if vs else None

    def expr(self, t, d=0):
        r = self.r
        if d > 3 or r.random() < 0.25:
            v = self.var_of(t)
            if v and r.random() < 0.7:
                return v
            return self.lit(t)
        a = lambda: self.expr(t, d + 1)
        if t == "f64":
            k = r.randrange(6)
            if k == 0:
                x, op, y = a(), r.choice(["+", "-", "*", "/"]), a()
                if op == "+" and "0.0" in (x, y):
                    # GCC 14 folds -(double)n + 0.0 to -(double)n (-0, not +0)
                    x, y = ("1.0" if v == "0.0" else v for v in (x, y))
                return "(%s %s %s)" % (x, op, y)
            if k == 1:
                return "(-%s)" % a()
            if k == 2:
                return "f64(%s)" % self.expr(r.choice(list(TYPES)), d + 1)
            if k == 3:
                return "(if %s { %s } else { %s })" % (self.cond(d + 1), a(), a())
            if k == 4:
                return "(%s * f64(tick(&st, %d)))" % (a(), r.randrange(10))
            return a()
        k = r.randrange(11)
        if k == 0:
            return "(%s %s %s)" % (a(), r.choice(self.arith()), a())
        if k == 1:
            return "(%s %s %s)" % (a(), r.choice(["&", "|", "^"]), a())
        if k == 2:  # divisor 1..8: no division by zero, no MIN / -1
            return "(%s %s ((%s & %s(7)) + %s(1)))" % (a(), r.choice(["/", "%"]), a(), t, t)
        if k == 3:  # count in 0..bits-1
            return "(%s %s (%s & %s(%d)))" % (a(), r.choice(["<<", ">>"]), a(), t, TYPES[t] - 1)
        if k == 4:
            if r.random() < 0.3:
                return "(~%s)" % a()
            return ("(-%s)" % a()) if t in SIGNED and self.checked() else ("(-%%%s)" % a())
        if k == 5:
            u = r.choice(list(TYPES))  # not from f64: out of range panics
            return "%s(%s)" % (self.conv(t), self.expr(u, d + 1))
        if k == 6:
            return "(if %s { %s } else { %s })" % (self.cond(d + 1), a(), a())
        if k == 7:
            return "%s%%(tick(&st, int%%(%s)))" % (t, a())
        if k == 8:
            return "mix_%s(%s, %s)" % (t, a(), a())
        if k == 9:  # ks is a literal of constants only read: static data (gxl_)
            return r.choice(["%s%%(xs[%s])", "%s%%(ks[%s])", "%s%%(pick(ks, %s))"]) % (t, self.index())
        return a()

    def checked(self):  # now and then a checked operation: overflow panics
        return self.r.random() < 0.08

    def arith(self):
        return ["+", "-", "*"] if self.checked() else ["+%", "-%", "*%"]

    def conv(self, t):
        return t if self.checked() else t + "%"

    def index(self):
        return "int(tick(&st, %d)) & 7" % self.r.randrange(100)

    def cond(self, d=0):
        r = self.r
        k = r.randrange(5)
        t = r.choice(ALL)
        if k == 0 or d > 3:
            return "%s %s %s" % (self.expr(t, d + 1), r.choice(["<", "<=", "==", "!=", ">", ">="]), self.expr(t, d + 1))
        if k == 1:
            return "(%s && %s)" % (self.cond(d + 1), self.cond(d + 1))
        if k == 2:
            return "(%s || %s)" % (self.cond(d + 1), self.cond(d + 1))
        if k == 3:
            return "!(%s)" % self.cond(d + 1)
        return "tick(&st, %d) %% 3 == 0" % r.randrange(10)

    def emit(self, s):
        self.out.append("\t" * (self.depth + 1) + s)

    def stmt(self):
        r = self.r
        k = r.randrange(10)
        if not self.vars or k == 0:
            t = r.choice(ALL)
            v = self.name("v")
            self.emit("mut %s := %s" % (v, self.expr(t)))
            self.vars.append((v, t))
            return
        muts = [x for x in self.vars if not x[0].startswith("j")]  # loop variables are immutable
        if not muts:
            return
        v, t = r.choice(muts)
        if k in (1, 2):
            self.emit("%s = %s" % (v, self.expr(t)))
        elif k == 3:
            ops = ["+", "-", "*", "/"] if t == "f64" else self.arith() + ["&", "|", "^"]
            self.emit("%s %s= %s" % (v, r.choice(ops), self.expr(t)))
        elif k == 4 and t != "f64":
            self.emit("%s%s" % (v, r.choice(["++", "--"]) if self.checked() else r.choice([" +%= 1", " -%= 1"])))
        elif k == 5 and t != "f64":
            self.emit("xs[%s] %s= %s" % (self.index(), r.choice(["", "+%", "^"]), "int%%(%s)" % self.expr(t)))
        elif k == 6 and t != "f64":
            self.emit("st.log %s= %s" % (r.choice(["", "+%", "^"]), "int%%(%s)" % self.expr(t)))
        elif k == 7 and self.depth < 3:
            self.emit("if %s {" % self.cond())
            self.block()
            self.emit("} else {")
            self.block()
            self.emit("}")
        elif k == 8 and self.depth < 3:
            i = self.name("j")
            self.emit("for %s in 0..%d {" % (i, r.randrange(1, 4)))
            self.vars.append((i, "int"))
            self.block()
            self.vars.remove((i, "int"))
            self.emit("}")
        else:
            self.emit('println("%s ${%s}")' % (v, v))

    def block(self):
        self.depth += 1
        keep = list(self.vars)
        for _ in range(self.r.randrange(1, 4)):
            self.stmt()
        self.vars = keep  # names declared inside go out of scope
        self.depth -= 1

    def program(self):
        for t in self.r.sample(ALL, 6):  # something of most widths to start from
            v = self.name("v")
            self.emit("mut %s := %s" % (v, self.lit(t)))
            self.vars.append((v, t))
        for _ in range(self.r.randrange(15, 40)):
            self.stmt()
        head = ["// tests/difffuzz.py %s" % sys.argv[1], "struct St {", "\tlog int", "}", "",
                "fn tick(mut s &St, v int) int {", "\ts.log = s.log *% 31 +% v", "\treturn v", "}", ""]
        head += ["fn pick(ys []int, i int) int {", "\treturn ys[i % ys.len]", "}", ""]
        for t in TYPES:
            head += ["fn mix_%s(a %s, b %s) %s {" % (t, t, t, t), "\treturn a *%% %s(3) +%% (b ^ %s(5))" % (t, t), "}", ""]
        body = ["fn main() {", "\tmut st := St{log: 0}", "\tmut xs := list[int]{}", "\tfor k in 0..8 {",
                "\t\txs.push(k * 7)", "\t}",
                "\tks := [%s]" % ", ".join(str(self.r.randrange(-1000, 1000)) for _ in range(8))] + self.out
        for v, t in self.vars:
            body.append('\tprintln("%s ${%s}")' % (v, v))
        body += ['\tprintln("xs ${xs[0]} ${xs[1]} ${xs[2]} ${xs[3]} ${xs[4]} ${xs[5]} ${xs[6]} ${xs[7]}")',
                 '\tprintln("log ${st.log}")', "}"]
        return "\n".join(head + body) + "\n"


print(Gen(int(sys.argv[1])).program(), end="")
