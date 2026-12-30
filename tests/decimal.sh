#!/bin/sh
# make check-decimal [N=20000] [SEED=1]: decimal arithmetic against Python's
# decimal module, operation by operation, digit for digit. Needs python3.
set -eu
n=${N:-20000}
seed=${SEED:-1}
[ "$n" -ge 1 ] || { echo "FAIL: check-decimal: N=$n: nothing to compare" >&2; exit 1; }
export GXC=${GXC:-$(pwd)/gxc}
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
sh tools/gx -o "$tmp/calc" tests/decimal/calc.gx
python3 tests/decimal/diff.py "$seed" "$n" "$tmp/ops" "$tmp/expected"
[ -s "$tmp/expected" ] || { echo "FAIL: check-decimal: no expected results from Python" >&2; exit 1; }
"$tmp/calc" < "$tmp/ops" > "$tmp/got"
if ! cmp -s "$tmp/expected" "$tmp/got"; then
	paste -d '|' "$tmp/ops" "$tmp/expected" "$tmp/got" | awk -F'|' '($2 "") != ($3 "") { print "FAIL: " $1 ": python " $2 ", G " $3; if (++k == 10) exit }'
	exit 1
fi
echo "check-decimal: $n operations agree with Python's decimal"
