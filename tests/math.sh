#!/bin/sh
# make check-math: lib/math.gx against the C functions it is ported from
# (FreeBSD msun), bit for bit on 100000 inputs per function, NaN payloads
# aside. tests/math/golden holds the checksum of each function's column of
# results as msun printed it; `sh tests/math.sh -u` downloads and builds msun
# (tests/math/msun.sh: curl, gcc) and writes the golden file from that.
set -eu
command -v python3 > /dev/null || { echo "check-math: needs python3" >&2; exit 1; }
export GXC=${GXC:-$(pwd)/gxc}
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
names="exp expm1 log log2 log10 log1p cbrt hypot pow sin cos tan asin acos atan atan2 sin_cos.sin sin_cos.cos sinh cosh tanh asinh acosh atanh"
sh tools/gx -o "$tmp/gen" tests/math/gen.gx
"$tmp/gen" > "$tmp/g.out"
if [ "${1:-}" = -u ]; then
	sh tests/math/msun.sh "$tmp/msun"
	"$tmp/msun/ref" > "$tmp/c.out"
	python3 -I tests/math/sums.py "$tmp/c.out" > tests/math/golden
	echo "blessed: tests/math/golden"
fi
python3 -I tests/math/sums.py "$tmp/g.out" > "$tmp/g.sum"
if diff -u tests/math/golden "$tmp/g.sum"; then
	echo "check-math: $(echo $names | wc -w) functions, 100000 inputs each, same bits as msun"
else
	echo "FAIL: check-math: lib/math.gx differs from msun (the lines above); sh tests/math.sh -u rebuilds the reference" >&2
	exit 1
fi
