#!/bin/sh
# gxc -v (gx vet): tests/vet/*.gx against their .want (what the rules find
# and what they leave alone), then the tree's own findings against
# tests/vet.floor, a count per rule that is held, not raised: a new
# finding fails (rewrite it in the new idiom), and so does a count below
# its floor (lower the floor: the ratchet only turns one way).
set -eu
bin=${GXC:-./gxc}
floor=tests/vet.floor
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
trap 'exit 1' HUP INT PIPE TERM
n=0
for f in tests/vet/*.gx; do
	b=${f%.gx}
	n=$((n + 1))
	"$bin" -v "$f" > "$tmp/out" || [ $? -eq 1 ] || { echo "FAIL: vet: $f: gxc -v failed" >&2; exit 1; }
	diff -u "$b.want" "$tmp/out" || { echo "FAIL: vet: $f: not as wanted" >&2; exit 1; }
done
[ "$n" -gt 0 ] || { echo "FAIL: vet: no tests/vet/*.gx" >&2; exit 1; }
# the rules, from vet.c's own list
sed -n 's|^ \*   \([a-z][a-z-]*\)  *[a-z`].*|\1|p' src/vet.c > "$tmp/rules"
[ "$(wc -l < "$tmp/rules")" -ge 5 ] || { echo "FAIL: vet: found $(wc -l < "$tmp/rules") rules in src/vet.c: has its list changed?" >&2; exit 1; }
for f in lib/*.gx examples/*.gx examples/*/*.gx tools/*.gx coreutils/*.gx; do
	"$bin" -v "$f" || [ $? -eq 1 ] || { echo "FAIL: vet: $f: gxc -v failed" >&2; exit 1; }
done > "$tmp/found"
bad=0
while read -r r; do
	have=$(grep -c " vet $r: " "$tmp/found" || true)
	want=$(sed -n "s/^$r  *\\([0-9][0-9]*\\)\$/\\1/p" "$floor")
	[ -n "$want" ] || { echo "FAIL: vet: no floor for $r in $floor" >&2; bad=1; continue; }
	if [ "$have" -gt "$want" ]; then
		grep " vet $r: " "$tmp/found" >&2
		echo "FAIL: vet: $r: $have findings, the floor is $want: rewrite the new ones" >&2
		bad=1
	elif [ "$have" -lt "$want" ]; then
		echo "FAIL: vet: $r: $have findings, the floor is $want: lower it to $have in $floor" >&2
		bad=1
	fi
done < "$tmp/rules"
[ "$bad" -eq 0 ] || exit 1
echo "vet: ok ($n programs, $(wc -l < "$tmp/found") findings held by the floor)"
