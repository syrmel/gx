#!/bin/sh
# pico.gx against picohttpparser itself: requests, responses, header blocks and
# chunked bodies (every literal of the original's test.c, and generated ones:
# valid, mutated, truncated at every length, last_len at splits, the decoder fed
# in pieces; ref/picogen.py) through the original built from picohttpparser.c
# (ref/pico_dump.c) and through the port (picohttpparser/dump.gx): every return
# value, output, header and decoder state equal. The original's tests are C
# programs on its C API; this is their inputs and many more. The originals are
# fetched by tests/corpus/fetch.sh into $CORPUS_DIR (default
# $TMPDIR/corpus-src); with no network and no copy this says SKIPPED. Honours
# GXC and CC; N (generated inputs of each kind, 2000) and SEEDS ("1 2 3").
set -eu
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
export GXC=${GXC:-./gxc} GX_CACHE="$tmp/cache"
cc=${CC:-cc}
fail() { echo "FAIL: corpus picohttpparser: $*" >&2; exit 1; }
src=${CORPUS_DIR:-${TMPDIR:-/tmp}/corpus-src}
sh tests/corpus/fetch.sh "$src" > "$tmp/fetch.out" 2>&1 || {
	rc=$?
	cat "$tmp/fetch.out" >&2
	[ "$rc" = 3 ] || exit 1 # a changed pinned file is a failure; only no network is a skip
	exec sh tests/skip.sh network "corpus picohttpparser: the originals are not available (tests/corpus/fetch.sh needs the network once)"
}
orig=$src/picohttpparser
sh tools/gx -o "$tmp/dump" tests/corpus/picohttpparser/dump.gx || fail "build"
. tests/corpus/rustlib.sh
ports=$tmp/dump
[ -z "$rustbin" ] || ports="$ports $rustbin/pico_dump"
# without -msse4.2: the byte loops, which are what the ports have
$cc -O1 -w -I"$orig" -o "$tmp/pico_dump" tests/corpus/ref/pico_dump.c "$orig/picohttpparser.c" || fail "oracle build"
n=0
for seed in ${SEEDS:-1 2 3}; do
	python3 -I tests/corpus/ref/picogen.py "$orig/test.c" "$seed" "${N:-2000}" "$tmp/in" > /dev/null || fail "picogen"
	"$tmp/pico_dump" "$tmp/in" > "$tmp/c.out" || fail "oracle (seed $seed): status $?"
	[ -s "$tmp/in" ] && [ -s "$tmp/c.out" ] || fail "no inputs, or the oracle printed nothing (seed $seed)"
	for p in $ports; do
		"$p" "$tmp/in" > "$tmp/g.out" 2> "$tmp/g.err" ||
			fail "$(basename "$p") (seed $seed): $(head -n 3 "$tmp/g.err")"
		cmp -s "$tmp/c.out" "$tmp/g.out" || {
			diff "$tmp/c.out" "$tmp/g.out" | head -n 10 >&2
			fail "$(basename "$p") (seed $seed) differs from picohttpparser"
		}
		n=$((n + $(grep -c -v '^h name' "$tmp/c.out")))
	done
done
# the benchmark mode
"$tmp/pico_dump" bench 3 "$tmp/in" > "$tmp/c.out" || fail "oracle bench"
for p in $ports; do
	"$p" bench 3 "$tmp/in" > "$tmp/g.out" || fail "$(basename "$p") bench: status $?"
	cmp -s "$tmp/c.out" "$tmp/g.out" || fail "$(basename "$p") bench: $(cat "$tmp/g.out") against $(cat "$tmp/c.out")"
done
# what the port must also do: refuse headers kept past the pool that holds
# their buffer
cp tests/corpus/picohttpparser/pico.gx "$tmp/pico.gx"
cat > "$tmp/dangling.gx" <<'GX'
import "pico.gx"
import "lib/os.gx"

fn main() {
	mut h := []pico.Header.zero(4)
	mut n := 4
	pool {
		text := "Host: example.com\r\n\r\n" + os.args()[0]
		_ := pico.parse_only_headers(text, h, &n, 0)
	}
	println(h[0].value)
}
GX
# the same program with no pool is accepted: the refusal below is the pool's
cat > "$tmp/nopool.gx" <<'GX'
import "pico.gx"
import "lib/os.gx"

fn main() {
	mut h := []pico.Header.zero(4)
	mut n := 4
	text := "Host: example.com\r\n\r\n" + os.args()[0]
	_ := pico.parse_only_headers(text, h, &n, 0)
	println(h[0].value)
}
GX
"$GXC" -o "$tmp/nopool.c" "$tmp/nopool.gx" 2> "$tmp/nopool.err" || fail "the same program with no pool: refused: $(head -n 3 "$tmp/nopool.err")"
! "$GXC" -o "$tmp/dangling.c" "$tmp/dangling.gx" 2> "$tmp/dangling.err" || fail "headers kept past their buffer's pool: accepted"
grep -q 'E2013' "$tmp/dangling.err" || fail "headers kept past their buffer's pool: $(head -n 3 "$tmp/dangling.err")"
[ "$n" -gt 0 ] || fail "no result was compared"
echo "corpus picohttpparser: ok ($n differential results)"
