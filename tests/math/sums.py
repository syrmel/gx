# python3 -I tests/math/sums.py FILE: "name sha256" for each function's column of
# result bits in FILE (gen.gx's or ref.c's output); every NaN counts as the same
# one, since C libraries differ in a NaN's sign and payload.
import hashlib
import sys

NAMES = "exp expm1 log log2 log10 log1p cbrt hypot pow sin cos tan asin acos atan atan2 sin_cos.sin sin_cos.cos sinh cosh tanh asinh acosh atanh".split()


def norm(u):
    return "nan" if (u >> 52) & 0x7FF == 0x7FF and u & ((1 << 52) - 1) else str(u)


cols = [[] for _ in NAMES]
for line in open(sys.argv[1]):
    f = line.split()
    for k in range(len(NAMES)):
        cols[k].append(norm(int(f[2 + k])))
for name, col in zip(NAMES, cols):
    print(name, hashlib.sha256("\n".join(col).encode()).hexdigest()[:16])
