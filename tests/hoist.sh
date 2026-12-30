#!/bin/sh
# Evaluation order in the emitted C, not in what a C compiler does with it:
# tests/hoist/NAME.gx has one call whose arguments may panic, and NAME.want
# lists the lines (fixed strings) its C must hold, each argument but the last
# in a `gxt_N const` temporary before the call. Catches a hoisting hole even
# where cc happens to evaluate left to right. Honours GXC.
set -eu
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
GXC=${GXC:-./gxc}
fail=0
n=0
for f in tests/hoist/*.gx; do
	b=${f%.gx}
	"$GXC" -o "$tmp/c" "$f" || { echo "FAIL: hoist: gxc refused $f" >&2; fail=$((fail + 1)); continue; }
	sed 's/gxt_[0-9][0-9]*/gxt_N/g' "$tmp/c" > "$tmp/n"
	while IFS= read -r want; do
		n=$((n + 1))
		grep -qF -- "$want" "$tmp/n" || { echo "FAIL: hoist: $f: C lacks: $want" >&2; fail=$((fail + 1)); }
	done < "$b.want"
done
[ "$fail" -eq 0 ] || exit 1
echo "hoist: ok ($n lines in $(ls tests/hoist/*.gx | wc -l) programs)"
