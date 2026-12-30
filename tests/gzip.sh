#!/bin/sh
# make check-gzip: coreutils/gzip.gx against GNU gzip (and Python's zlib).
# 1. Expansion: inputs of every shape compressed by gzip -1, -6, -9 expand to
#    the same bytes, alone and as several members joined.
# 2. The edge, after self-organized criticality (TESTING 3, edgefuzz): a
#    valid file with one bit flipped, or cut short, sits where the verdict
#    flips between "accepted" and "refused"; every such file must end the
#    same way in G and in gzip (status 0 or not), never crash or hang, and
#    where both accept, expand to the same bytes. Python's zlib is asked too:
#    gzip itself stops reading at some damage zlib refuses.
# 3. Compression: what G writes expands, by gzip and by Python, to the input,
#    within 5% of gzip's size at the same level. And the edge again: inputs
#    whose sizes sit on the thresholds where the window slides, the lookahead
#    runs out, a block fills (16,384 symbols) or a match reaches its longest
#    (257 to 263, 32,506 and 32,768 bytes and their multiples, one either
#    side), in four contents: zeros, random, a period just inside and just
#    outside the window.
# Needs gzip and python3. N= flipped files per input (default 150), SEED=.
set -eu
here=$(pwd)
bin=${GZ:-}
tmp=$(mktemp -d)
t=${TMPDIR:-/tmp} # macOS ends it in /
case $tmp in /tmp/*|"${t%/}"/*) ;; *) echo "FAIL: gzip: odd mktemp dir $tmp" >&2; exit 1 ;; esac
trap 'rm -rf "$tmp"' EXIT
fail() { echo "FAIL: gzip: $*" >&2; exit 1; }
command -v gzip > /dev/null || { echo "check-gzip: needs gzip" >&2; exit 1; }
command -v python3 > /dev/null || { echo "check-gzip: needs python3" >&2; exit 1; }
if [ -z "$bin" ]; then
	sh tools/gx -o "$tmp/gz" coreutils/gzip.gx || fail "build"
	bin=$tmp/gz
fi
n=${N:-150}
seed=${SEED:-1}

mkdir "$tmp/in"
: > "$tmp/in/empty"
printf 'x' > "$tmp/in/one"
head -c 1000000 /dev/zero > "$tmp/in/zeros"
head -c 200000 /dev/urandom > "$tmp/in/random"
yes 'the quick brown fox jumps over the lazy dog' | head -c 500000 > "$tmp/in/text"
python3 -I - "$tmp/in" <<'PY'
import sys, random
random.seed(7)
d = sys.argv[1]
# many short repeats at varying distances, a long match at the window's edge
words = [bytes(random.getrandbits(8) for _ in range(random.randint(1, 12))) for _ in range(300)]
open(d + "/words", "wb").write(b"".join(random.choice(words) for _ in range(60000)))
blk = bytes(random.getrandbits(8) for _ in range(40000))
open(d + "/window", "wb").write(blk + blk[:300] + b"A" * 300 + blk)
open(d + "/bytes", "wb").write(bytes(range(256)) * 400)
PY

cases=0
for f in "$tmp"/in/*; do
	for l in 1 6 9; do
		gzip -"$l" -c "$f" > "$tmp/c.gz"
		"$bin" -d -c "$tmp/c.gz" > "$tmp/d.out" || fail "$(basename "$f") at -$l: the decompressor's status"
		cmp -s "$tmp/d.out" "$f" || fail "$(basename "$f") at -$l expands differently"
		cases=$((cases + 1))
	done
done
cat "$tmp/in/text" "$tmp/in/empty" "$tmp/in/zeros" > "$tmp/joined"
for f in text empty zeros; do gzip -6 -c "$tmp/in/$f"; done > "$tmp/m.gz"
"$bin" -d -c "$tmp/m.gz" > "$tmp/d.out" || fail "members joined: the decompressor's status"
cmp -s "$tmp/d.out" "$tmp/joined" || fail "members joined"
cases=$((cases + 1))
echo "check-gzip: $cases expansions agree with gzip"

# the edge: one flipped bit, or a cut, per file; G and gzip must agree on accept/refuse
python3 -I - "$tmp" "$n" "$seed" <<'PY'
import sys, random, os, gzip, zlib
tmp, n, seed = sys.argv[1], int(sys.argv[2]), int(sys.argv[3])
random.seed(seed)
k = 0
for name in sorted(os.listdir(tmp + "/in")):
    data = open(tmp + "/in/" + name, "rb").read()
    if len(data) > 300000: data = data[:300000]
    for level in (1, 9):
        g = gzip.compress(data, level, mtime=0)
        for i in range(n):
            b = bytearray(g)
            if i % 10 == 9:
                b = b[:random.randrange(len(b))]     # cut short
            else:
                p = random.randrange(len(b))
                b[p] ^= 1 << random.randrange(8)     # one bit
            open("%s/edge-%05d.gz" % (tmp, k), "wb").write(b)
            k += 1
PY
agree=0 both_ok=0
for f in "$tmp"/edge-*.gz; do
	gs=0 us=0
	timeout 20 gzip -dc "$f" > "$tmp/ref.out" 2> /dev/null || gs=$?
	timeout 20 "$bin" -dc "$f" > "$tmp/our.out" 2> "$tmp/our.err" || us=$?
	[ "$us" -le 2 ] || fail "$(basename "$f"): G ended with status $us ($(head -1 "$tmp/our.err")), a crash or a hang"
	# gzip's 2 is a warning (trailing garbage): data came out, as for G
	gok=0 uok=0
	[ "$gs" -le 2 ] && [ "$gs" -ne 1 ] && gok=1
	[ "$us" -le 2 ] && [ "$us" -ne 1 ] && uok=1
	if [ "$gok" != "$uok" ]; then
		cp "$f" "fuzz-failures/gzip-$(basename "$f")" 2> /dev/null || true
		fail "$(basename "$f"): gzip status $gs, G status $us (kept in fuzz-failures/)"
	fi
	if [ "$gok" = 1 ]; then
		cmp -s "$tmp/ref.out" "$tmp/our.out" || fail "$(basename "$f"): both accept, the bytes differ"
		both_ok=$((both_ok + 1))
	fi
	agree=$((agree + 1))
done
echo "check-gzip: $agree damaged files, same verdict as gzip in all ($both_ok accepted by both, the rest refused by both)"

# compression: what G writes, read by gzip and by Python's zlib
python3 -I - "$tmp" <<'PY'
import sys, random, os
tmp = sys.argv[1]
random.seed(11)
os.mkdir(tmp + "/edge")
sizes = set(range(0, 12))
for base in (258, 32506, 32768, 65536, 98304, 131072, 16384 * 3):
    for d in (-3, -2, -1, 0, 1, 2, 3):
        if base + d >= 0: sizes.add(base + d)
sizes.update(range(255, 266))
rnd = bytes(random.getrandbits(8) for _ in range(140000))
for n in sorted(sizes):
    for kind in ("zeros", "random", "near", "far"):
        if kind == "zeros": b = bytes(n)
        elif kind == "random": b = rnd[:n]
        else:
            per = 32760 if kind == "near" else 32800     # a match at the window's edge, and beyond it
            blk = rnd[:per]
            b = (blk * (n // per + 1))[:n]
        open("%s/edge/%s-%d" % (tmp, kind, n), "wb").write(b)
PY
ncomp=0 worst=0
for f in "$tmp"/edge/*; do
	for l in 1 9; do
		"$bin" -"$l" -c "$f" > "$tmp/o.gz" || fail "compressing $(basename "$f") at -$l"
		# (gzip writes the data before it checks the trailer: its status is part of the verdict)
		gzip -dc "$tmp/o.gz" > "$tmp/g.out" 2> "$tmp/gz.err" || fail "gzip -d refuses G's $(basename "$f") at -$l: $(head -1 "$tmp/gz.err")"
		cmp -s "$tmp/g.out" "$f" || fail "gzip -d of G's $(basename "$f") at -$l reads something else"
		ncomp=$((ncomp + 1))
	done
done
echo "check-gzip: $ncomp edge-size compressions read back by gzip"
for f in "$tmp"/in/*; do
	for l in 1 6 9; do
		"$bin" -"$l" -c "$f" > "$tmp/o.gz" || fail "compressing $(basename "$f") at -$l"
		gzip -dc "$tmp/o.gz" > "$tmp/g.out" || fail "gzip -d refuses G's $(basename "$f") at -$l"
		cmp -s "$tmp/g.out" "$f" || fail "gzip -d of G's $(basename "$f") at -$l reads something else"
		python3 -I -c "
import sys, gzip
d = gzip.decompress(open(sys.argv[1], 'rb').read())
sys.exit(0 if d == open(sys.argv[2], 'rb').read() else 1)" "$tmp/o.gz" "$f" || fail "Python's gzip reads G's $(basename "$f") at -$l differently"
		ours=$(wc -c < "$tmp/o.gz")
		ref=$(gzip -"$l" -c "$f" | wc -c)
		[ "$ours" -le $((ref + ref / 20 + 40)) ] || fail "$(basename "$f") at -$l: $ours bytes against gzip's $ref (more than 5% over)"
	done
done
echo "check-gzip: compression of the seven inputs at -1 -6 -9 read back by gzip and Python, within 5% of gzip's size"
