#!/bin/sh
# R2 (SPEC "how old a place may reach"): a list or slice in a field of a pool's
# own local lives in that pool, unless anything older may have reached what the
# local holds. tests/listhome/bad_*.gx each find a way for it to: gxc refuses
# each at its "// BUG CODE" line, and built with the escape errors off (-P,
# GX_POOL_DEBUG=1) it panics, so the refusal is no false one. The accepted side
# is tests/run/listhome.gx.
set -eu
GXC=${GXC:-./gxc}
CC=${CC:-cc}
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
n=0
for f in tests/listhome/bad_*.gx; do
	line=$(grep -n '// BUG E[0-9]*$' "$f" | cut -d: -f1)
	code=$(sed -n 's|.*// BUG \(E[0-9]*\)$|\1|p' "$f")
	! "$GXC" "$f" > /dev/null 2> "$tmp/err" || { echo "FAIL: listhome: $f accepted" >&2; exit 1; }
	head -n 1 "$tmp/err" | grep -q "^$f:$line:.*\[$code\]" ||
		{ echo "FAIL: listhome: $f: expected $code at line $line, got: $(head -n 1 "$tmp/err")" >&2; exit 1; }
	GXC_MUTATE=all "$GXC" -P "$f" > "$tmp/p.c" 2> "$tmp/err" ||
		{ echo "FAIL: listhome: $f: refused by more than an escape rule: $(head -n 1 "$tmp/err")" >&2; exit 1; }
	$CC -std=c11 -w -o "$tmp/p" "$tmp/p.c" -lm -lpthread || { echo "FAIL: listhome: $f: C" >&2; exit 1; }
	! GX_POOL_DEBUG=1 "$tmp/p" > /dev/null 2> "$tmp/err" || { echo "FAIL: listhome: $f ran clean with escape errors off" >&2; exit 1; }
	grep -q ': panic: provenance: ' "$tmp/err" ||
		{ echo "FAIL: listhome: $f: no provenance panic: $(head -n 1 "$tmp/err")" >&2; exit 1; }
	n=$((n + 1))
done
[ $n -ge 50 ] || { echo "FAIL: listhome: only $n programs" >&2; exit 1; }
echo "listhome: ok ($n unsound forms refused, each harmful without the refusal)"
