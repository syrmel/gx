#!/bin/sh
# GX_HASH_SEED: a number fixes the maps' hash key (instruction counts repeat,
# tests/irbench.sh); an empty value is as if unset; anything else stops the
# program with status 2. Honours GXC.
set -eu
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
export GXC=${GXC:-./gxc} GX_CACHE="$tmp/cache"
fail() { echo "FAIL: hashseed: $*" >&2; exit 1; }
cat > "$tmp/p.gx" <<'P'
fn main() {
	mut m := map[string]int{}
	m["a"] = 1
	println("${m["a"]}")
}
P
sh tools/gx -o "$tmp/p" "$tmp/p.gx"
for s in 1 0x2a 0 18446744073709551615 ""; do
	[ "$(GX_HASH_SEED=$s "$tmp/p")" = 1 ] || fail "seed '$s'"
done
for s in zz 12x -1x; do
	st=0
	GX_HASH_SEED=$s "$tmp/p" > /dev/null 2> "$tmp/err" || st=$?
	[ $st -eq 2 ] || fail "seed '$s': status $st"
	grep -q 'GX_HASH_SEED: not a number' "$tmp/err" || fail "seed '$s': message: $(cat "$tmp/err")"
done
echo "hashseed: ok"
