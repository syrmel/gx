#!/bin/sh
# te.gx against tinyexpr itself: expressions (every string of the original's
# smoke.c, and generated ones; ref/tegen.py) through the original built from
# tinyexpr.c (ref/te_dump.c, with each configuration's -D flags) and through
# the port (tinyexpr/dump.gx): each expression's error position, or its folded
# tree and its values, equal bit for bit. The original's tests are C programs
# on its C API; these are their expressions and many more. The originals are
# fetched by tests/corpus/fetch.sh into $CORPUS_DIR (default
# $TMPDIR/corpus-src); with no network and no copy this says SKIPPED. Honours
# GXC and CC; N (generated expressions, 3000) and SEEDS ("1 2 3").
set -eu
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
export GXC=${GXC:-./gxc} GX_CACHE="$tmp/cache"
cc=${CC:-cc}
fail() { echo "FAIL: corpus tinyexpr: $*" >&2; exit 1; }
src=${CORPUS_DIR:-${TMPDIR:-/tmp}/corpus-src}
sh tests/corpus/fetch.sh "$src" > "$tmp/fetch.out" 2>&1 || {
	rc=$?
	cat "$tmp/fetch.out" >&2
	[ "$rc" = 3 ] || exit 1 # a changed pinned file is a failure; only no network is a skip
	exec sh tests/skip.sh network "corpus tinyexpr: the originals are not available (tests/corpus/fetch.sh needs the network once)"
}
orig=$src/tinyexpr
sh tools/gx -o "$tmp/dump" tests/corpus/tinyexpr/dump.gx || fail "build"
. tests/corpus/rustlib.sh
ports=$tmp/dump
[ -z "$rustbin" ] || ports="$ports $rustbin/te_dump"
n=0
while read -r config flags; do
	# no fused multiply-add, as G's own float operations
	$cc -O1 -w -ffp-contract=off $flags -I"$orig" -o "$tmp/te_dump" tests/corpus/ref/te_dump.c -lm || fail "oracle build ($flags)"
	for seed in ${SEEDS:-1 2 3}; do
		python3 -I tests/corpus/ref/tegen.py "$orig/smoke.c" "$seed" "${N:-3000}" "$tmp/exprs"
		"$tmp/te_dump" "$tmp/exprs" > "$tmp/c.out" || fail "oracle ($config, seed $seed): status $?"
		[ -s "$tmp/exprs" ] && [ -s "$tmp/c.out" ] || fail "no expressions, or the oracle printed nothing ($config, seed $seed)"
		for p in $ports; do
			"$p" "$config" "$tmp/exprs" > "$tmp/g.out" 2> "$tmp/g.err" ||
				fail "$(basename "$p") ($config, seed $seed): $(head -n 3 "$tmp/g.err"), after $(grep -c '^err' "$tmp/g.out") expressions"
			cmp -s "$tmp/c.out" "$tmp/g.out" || {
				diff "$tmp/c.out" "$tmp/g.out" | head -n 10 >&2
				k=$(cmp "$tmp/c.out" "$tmp/g.out" | sed 's/.*line //')
				fail "$(basename "$p"), $config (seed $seed): expression $(head -n "$k" "$tmp/c.out" | grep -c '^err') differs from tinyexpr"
			}
			n=$((n + $(wc -l < "$tmp/exprs")))
		done
	done
done <<'CONFIGS'
default
from_right -DTE_POW_FROM_RIGHT
nat_log -DTE_NAT_LOG
both -DTE_POW_FROM_RIGHT -DTE_NAT_LOG
CONFIGS
# the benchmark mode (the default configuration)
$cc -O1 -w -ffp-contract=off -I"$orig" -o "$tmp/te_dump" tests/corpus/ref/te_dump.c -lm || fail "oracle build"
"$tmp/te_dump" bench 3 "$tmp/exprs" > "$tmp/c.out" || fail "oracle bench"
for p in $ports; do
	"$p" bench 3 "$tmp/exprs" > "$tmp/g.out" || fail "$(basename "$p") bench: status $?"
	cmp -s "$tmp/c.out" "$tmp/g.out" || fail "$(basename "$p") bench: $(cat "$tmp/g.out") against $(cat "$tmp/c.out")"
done
[ "$n" -gt 0 ] || fail "no expression was compared"
echo "corpus tinyexpr: ok ($n differential expressions)"
