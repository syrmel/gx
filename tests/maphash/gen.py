# gen.py SEED N: a G program whose N int keys all hash to the same index
# slot (below 2^20) under the fast map hash, given GX_HASH_SEED=SEED. It
# inserts them, looks each up, deletes every other one and prints a
# checksum. The seed derivation and the integer hash (murmur3's finalizer,
# keyed by xor) are those of the runtime in src/emit.c.
import sys

M = (1 << 64) - 1
seed, n = int(sys.argv[1], 0), int(sys.argv[2])
z = (seed + 0x9E3779B97F4A7C15) & M
z = ((z ^ (z >> 30)) * 0xBF58476D1CE4E5B9) & M
z = ((z ^ (z >> 27)) * 0x94D049BB133111EB) & M
s0 = ((z ^ (z >> 31)) | 1) & M
C1, C2 = 0xFF51AFD7ED558CCD, 0xC4CEB9FE1A85EC53
I1, I2 = pow(C1, -1, 1 << 64), pow(C2, -1, 1 << 64)


def unfmix(h):
    h ^= h >> 33
    h = (h * I2) & M
    h ^= h >> 33
    h = (h * I1) & M
    return h ^ (h >> 33)


def signed(x):
    return x - (1 << 64) if x >> 63 else x


keys = [signed(unfmix(((j + 1) << 20 | 0x5A5A5) & M) ^ s0) for j in range(n)]
print("fn main() {")
print("\tkeys := [%s]" % ", ".join(str(k) for k in keys))
print("\tmut m := map[int]int{}")
print("\tfor i, k in keys {\n\t\tm[k] = i\n\t}")
print("\tmut sum := 0")
print("\tfor i, k in keys {\n\t\tif m[k] == i {\n\t\t\tsum++\n\t\t}\n\t}")
print("\tfor i, k in keys {\n\t\tif i % 2 == 0 {\n\t\t\tm.remove(k)\n\t\t}\n\t}")
print("\tmut left := 0")
print("\tfor i, k in keys {\n\t\tif m.has(k) {\n\t\t\tleft++\n\t\t}\n\t}")
print('\tprintln("${m.len} ${sum} ${left}")')
print("}")
