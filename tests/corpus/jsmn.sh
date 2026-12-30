#!/bin/sh
# jsmn.gx against jsmn itself: texts (every input of the original's
# test/tests.c, and generated ones: valid JSON of every shape, mutations,
# soup; ref/jsmngen.py) through the original built from jsmn.h
# (ref/jsmn_dump.c, with each configuration's -D flags) and through the port
# (jsmn/dump.gx), each parsed counting and with room for 0, 1, 2, 3, 5, 8 and
# 4096 tokens: the results, the parser's state and every token equal. The
# original's tests themselves are C programs on a C API; this is their inputs
# and many more. The originals are fetched by tests/corpus/fetch.sh into
# $CORPUS_DIR (default $TMPDIR/corpus-src); with no network and no copy this
# says SKIPPED. Honours GXC and CC; N (generated texts, 600) and SEED.
set -eu
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
export GXC=${GXC:-./gxc} GX_CACHE="$tmp/cache"
cc=${CC:-cc}
fail() { echo "FAIL: corpus jsmn: $*" >&2; exit 1; }
src=${CORPUS_DIR:-${TMPDIR:-/tmp}/corpus-src}
sh tests/corpus/fetch.sh "$src" > "$tmp/fetch.out" 2>&1 || {
	rc=$?
	cat "$tmp/fetch.out" >&2
	[ "$rc" = 3 ] || exit 1 # a changed pinned file is a failure; only no network is a skip
	exec sh tests/skip.sh network "corpus jsmn: the originals are not available (tests/corpus/fetch.sh needs the network once)"
}
orig=$src/jsmn
sh tools/gx -o "$tmp/dump" tests/corpus/jsmn/dump.gx || fail "build"
. tests/corpus/rustlib.sh
ports=$tmp/dump
[ -z "$rustbin" ] || ports="$ports $rustbin/jsmn_dump"
mkdir "$tmp/t"
python3 -W ignore tests/corpus/ref/jsmngen.py "$orig/test/tests.c" "${SEED:-1}" "${N:-600}" "$tmp/t"
n=0
while read -r config flags; do
	$cc -O1 -w $flags -I"$orig" -o "$tmp/jsmn_dump" tests/corpus/ref/jsmn_dump.c || fail "oracle build ($flags)"
	for f in "$tmp"/t/*.json; do
		"$tmp/jsmn_dump" "$f" > "$tmp/c.out"
		for p in $ports; do
			"$p" "$config" "$f" > "$tmp/g.out" 2>&1 || fail "$(basename "$p") ($config) on $(basename "$f"): $(head -n 3 "$tmp/g.out")"
			cmp -s "$tmp/c.out" "$tmp/g.out" || {
				diff "$tmp/c.out" "$tmp/g.out" | head -n 10 >&2
				fail "$(basename "$p"), $config ($flags) on $(basename "$f") (SEED=${SEED:-1}): $(head -c 120 "$f") differs from jsmn"
			}
			n=$((n + 1))
		done
	done
done <<'CONFIGS'
default
strict -DJSMN_STRICT
parent_links -DJSMN_PARENT_LINKS
both -DJSMN_STRICT -DJSMN_PARENT_LINKS
CONFIGS
# the benchmark mode, on one array of all the valid texts
$cc -O1 -w -I"$orig" -o "$tmp/jsmn_dump" tests/corpus/ref/jsmn_dump.c || fail "oracle build"
printf '[{"a":[1,true,null,"x\\u00e9"],"b":{"c":-2.5e3}},[],{},"s"]' > "$tmp/all.json"
"$tmp/jsmn_dump" bench 3 "$tmp/all.json" > "$tmp/c.out" || fail "oracle bench"
for p in $ports; do
	"$p" bench 3 "$tmp/all.json" > "$tmp/g.out" || fail "$(basename "$p") bench: status $?"
	cmp -s "$tmp/c.out" "$tmp/g.out" || fail "$(basename "$p") bench: $(cat "$tmp/g.out") against $(cat "$tmp/c.out")"
done
echo "corpus jsmn: ok ($n differential runs, $(ls "$tmp/t" | wc -l) texts)"
