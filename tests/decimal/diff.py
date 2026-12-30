#!/usr/bin/env python3
# tests/decimal.sh: random decimal operations (seed, count) and their
# results by Python's decimal module, under G's rules (SPEC 3):
# + - * exact; / to 28 significant digits (at most 28 places), half-up,
# without trailing zeros; div(b, n) half-up at n places; round half-up,
# round_even half-even, trunc towards zero (a smaller scale only).
#   diff.py SEED COUNT OPS EXPECTED
import random, sys
from decimal import Decimal, getcontext, ROUND_HALF_UP, ROUND_HALF_EVEN, ROUND_DOWN

getcontext().prec = 200
seed, count, ops_path, exp_path = int(sys.argv[1]), int(sys.argv[2]), sys.argv[3], sys.argv[4]
rnd = random.Random(seed)

def operand(nonzero=False, big=False):
    while True:
        digits = rnd.randint(13, 28) if big else rnd.randint(1, 12)
        c = rnd.randrange(10 ** (digits - 1) if digits > 1 else 0, 10 ** digits)
        scale = rnd.randint(0, 28) if big else rnd.randint(0, 10)
        s = str(c).rjust(scale + 1, "0")
        text = s[:len(s) - scale] + ("." + s[len(s) - scale:] if scale else "")
        if rnd.random() < 0.4:
            text = "-" + text
        if not nonzero or Decimal(text) != 0:
            return text

def show(d):
    if d == 0:
        d = abs(d)  # no negative zero
    return format(d, "f")

def quant(d, places, mode):
    return d.quantize(Decimal(1).scaleb(-places), rounding=mode)

def fit(d):
    # exact if the coefficient fits 96 bits, else rounded half-up at fewer places
    places = -d.as_tuple().exponent
    for k in range(places + 1):
        q = quant(d, places - k, ROUND_HALF_UP)
        if abs(q).scaleb(places - k) < 2 ** 96:
            return q
    raise ValueError("overflow")

def div(a, b):
    q = a / b
    ip = abs(int(q))
    digits = len(str(ip)) if ip else 0
    scale = max(0, 28 - digits)
    r = quant(q, scale, ROUND_HALF_UP)
    ip2 = abs(int(r))
    if ip2 and len(str(ip2)) + scale > 28 and scale > 0:
        r = quant(q, scale - 1, ROUND_HALF_UP)
    r = r.normalize() if r != 0 else Decimal(0)
    return show(r)

with open(ops_path, "w") as ops, open(exp_path, "w") as exp:
    for _ in range(count):
        op = rnd.choice(["add", "sub", "mul", "div", "divs", "round", "even", "trunc", "cmp", "fixed", "text"])
        big = op in ("add", "sub", "round", "even", "trunc", "cmp", "fixed", "text") and rnd.random() < 0.3
        a = operand(big=big)
        b = operand(nonzero=op in ("div", "divs"), big=big)
        n = rnd.randint(0, 12)
        A, B = Decimal(a), Decimal(b)
        if op == "add": r = show(fit(A + B))
        elif op == "sub": r = show(fit(A - B))
        elif op == "mul": r = show(A * B)
        elif op == "div": r = div(A, B)
        elif op == "divs":
            q = quant(A / B, n, ROUND_HALF_UP)
            if abs(q).scaleb(n) >= 2 ** 96:  # doesn't fit 96 bits at n places: G panics
                n = 0
                q = quant(A / B, 0, ROUND_HALF_UP)
            r = show(q)
        elif op in ("round", "even", "trunc"):
            mode = {"round": ROUND_HALF_UP, "even": ROUND_HALF_EVEN, "trunc": ROUND_DOWN}[op]
            r = show(A if n >= -A.as_tuple().exponent else quant(A, n, mode))
        elif op == "cmp": r = str((A > B) - (A < B))
        elif op == "fixed": r = show(quant(A, 2, ROUND_HALF_UP))
        else: r = show(A)
        ops.write(f"{op} {a} {b} {n}\n")
        exp.write(r + "\n")
