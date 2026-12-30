#!/bin/sh
# GX_MAX_MEMORY: a loop that allocates outside any pool panics at the
# allocating line once the arenas would pass the limit; the same loop with a
# pool per iteration runs under it; a value that isn't a size stops the
# program. Printing interpolations needs no pool: the text is made in print's
# scratch arena. Honours GXC and CC.
set -eu
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
export GXC=${GXC:-./gxc} GX_CACHE="$tmp/cache"
fail() { echo "FAIL: maxmem: $*" >&2; exit 1; }
cat > "$tmp/grow.gx" <<'P'
fn main() {
	mut m := map[string]string{}
	for i in 0..1000000 {
		m["k"] = "row ${i} with some padding"
		mut x := m["k"]; x = x // a copy (x := m["k"] would read the entry in place)
	}
	println("done")
}
P
sed 's/^\t\tm\["k"\] = \(.*\)$/\t\tpool {\n\t\tm["k"] = \1/; s/^\t\t\(mut x := m\["k"\].*\)$/\t\t\1\n\t\t}/' "$tmp/grow.gx" > "$tmp/pooled.gx"
sh tools/gx -o "$tmp/grow" "$tmp/grow.gx"
sh tools/gx -o "$tmp/pooled" "$tmp/pooled.gx"
[ "$("$tmp/grow")" = done ] || fail "no limit"
st=0
GX_MAX_MEMORY=4M "$tmp/grow" > /dev/null 2> "$tmp/err" || st=$?
[ $st -eq 2 ] || fail "over the limit: status $st"
# lines 4 and 5 both allocate on every iteration: whichever passes the limit first
grep -q 'grow.gx:[45]: panic: memory limit exceeded (GX_MAX_MEMORY)' "$tmp/err" || fail "message: $(cat "$tmp/err")"
[ "$(GX_MAX_MEMORY=4M "$tmp/pooled")" = done ] || fail "pooled loop under the limit"
[ "$(GX_MAX_MEMORY=4194304 "$tmp/pooled")" = done ] || fail "a limit in bytes"
# for ... pool { } frees each iteration's allocations like a pool block does
cat > "$tmp/forpool.gx" <<'P'
fn main() {
	mut n := 0
	for i in 0..300000 pool {
		s := "an iteration's string, long enough to matter: ${i} ${i} ${i} ${i} ${i}"
		n += s.len % 3
	}
	println("${n > 0}")
}
P
sh tools/gx -o "$tmp/forpool" "$tmp/forpool.gx"
[ "$(GX_MAX_MEMORY=1M "$tmp/forpool")" = true ] || fail "for ... pool under the limit"
# chunks pools keep for the next pool are not counted twice (gxr_chunkcache):
# 280 MB through nested pools, under 1 MB at a time
sh tools/gx -o "$tmp/reuse" tests/run/poolreuse.gx
[ "$(GX_MAX_MEMORY=1M "$tmp/reuse")" = 249000 ] || fail "pools reusing chunks under the limit"
# entries' blocks go back to their map and are taken again: a million
# entries replaced and deleted stay under 1 MB (at most live + 8 kept)
cat > "$tmp/churn.gx" <<'P'
struct E {
	name string
	tags []string
}

fn main() {
	mut m := map[string]E{}
	for i in 0..1000000 {
		pool {
			k := "k${i % 1000}"
			if i % 7 == 0 {
				m.remove(k)
			} else {
				m[k] = E{name: "entry ${i} with some padding", tags: ["t${i}", "u"]}
			}
		}
	}
	println("${m.len}")
}
P
sh tools/gx -o "$tmp/churn" "$tmp/churn.gx"
[ "$(GX_MAX_MEMORY=1M "$tmp/churn")" = 857 ] || fail "map churn under the limit"
cat > "$tmp/print.gx" <<'P'
fn main() {
	mut b := list[u8]{}
	for _ in 0..100000 {
		b.push('x')
	}
	big := string(b)
	for i in 0..1000000 {
		println("row ${i:08} ${f64(i) / 3.0:.2} ${decimal(i) / 7} ${i % 2 == 0}")
		if i % 100000 == 0 {
			eprintln("${i} ${big}")
		}
	}
}
P
sh tools/gx -o "$tmp/print" "$tmp/print.gx" 2> "$tmp/err"
[ ! -s "$tmp/err" ] || fail "print warned: $(cat "$tmp/err")"
GX_MAX_MEMORY=1M "$tmp/print" 2> /dev/null | tail -n 1 > "$tmp/out" || fail "printing interpolations over the limit"
[ "$(cat "$tmp/out")" = "row 00999999 333333.00 142857 false" ] || fail "print output: $(cat "$tmp/out")"
st=0
GX_MAX_MEMORY=4X "$tmp/pooled" > /dev/null 2> "$tmp/err" || st=$?
[ $st -eq 2 ] && grep -q 'GX_MAX_MEMORY=4X: not a size' "$tmp/err" || fail "a bad size: status $st"
# a slab's and a map's arrays count (0.22.0; before, a slab of plain structs
# grew past any limit: its entries live in malloc'd arrays, not arenas)
cat > "$tmp/slab.gx" <<'P'
struct E {
	a int
	b int
}
fn main() {
	mut sl := slab[E]()
	mut m := map[int]int{}
	for i in 0..2000000 {
		sl.add(E{a: i, b: i})
		m[i] = i
	}
	println("${sl.len} ${m.len}")
}
P
sh tools/gx -o "$tmp/slab" "$tmp/slab.gx"
[ "$("$tmp/slab")" = "2000000 2000000" ] || fail "slab: no limit"
st=0
GX_MAX_MEMORY=16M "$tmp/slab" > /dev/null 2> "$tmp/err" || st=$?
[ $st -eq 2 ] || fail "slab over the limit: status $st"
grep -Eq 'slab.gx:(9|10): panic: memory limit exceeded \(GX_MAX_MEMORY\)' "$tmp/err" || fail "slab message: $(cat "$tmp/err")"
GX_MAX_MEMORY=512M "$tmp/slab" > /dev/null || fail "slab under a limit it fits"
echo "maxmem: ok"
