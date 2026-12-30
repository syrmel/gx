#!/bin/sh
# lru.gx against groupcache's lru.go: scripts of cache operations (the cases of
# the original's tests that have string keys, and generated ones;
# ref/lrugen.py) through the original built by go from the fetched source
# (ref/lru_dump.go) and through the port (lru/dump.gx): every result, length
# and eviction equal, in order (clear()'s sorted: the original reports them in
# map order); and the benchmark's summary. The original's own tests run too.
# Fetched by tests/corpus/fetch.sh into $CORPUS_DIR (default
# $TMPDIR/corpus-src); without it, or without go or python3, this says
# SKIPPED. Honours GXC; N (generated scripts, 600), SEED, and BENCH=0 (no
# benchmark runs: tests/provcorpus.sh, under GX_POOL_DEBUG).
set -eu
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
export GXC=${GXC:-./gxc} GX_CACHE="$tmp/cache"
fail() { echo "FAIL: corpus lru: $*" >&2; exit 1; }
skip() { cause=$1; shift; exec sh tests/skip.sh "$cause" "corpus lru: $*"; }
command -v go > /dev/null || skip go "no go"
command -v python3 > /dev/null || skip python3 "no python3"
src=${CORPUS_DIR:-${TMPDIR:-/tmp}/corpus-src}
sh tests/corpus/fetch.sh "$src" > "$tmp/fetch.out" 2>&1 || {
	rc=$?
	cat "$tmp/fetch.out" >&2
	[ "$rc" = 3 ] || exit 1 # a changed pinned file is a failure; only no network is a skip
	skip network "the originals are not available (tests/corpus/fetch.sh needs the network once)"
}
orig=$src/lru/lru
export GOTOOLCHAIN=local GOPROXY=off GOFLAGS=-mod=mod
mkdir "$tmp/go" "$tmp/go/lru" "$tmp/t"
printf 'module corpus\n\ngo 1.21\n' > "$tmp/go/go.mod"
cp "$orig/lru.go" "$orig/lru_test.go" "$tmp/go/lru/"
cp tests/corpus/ref/lru_dump.go "$tmp/go/main.go"
(cd "$tmp/go" && go test ./lru > "$tmp/gotest.out" 2>&1) || { cat "$tmp/gotest.out" >&2; fail "the original's tests"; }
(cd "$tmp/go" && go build -o "$tmp/lru_go" .) || fail "go build"
sh tools/gx -o "$tmp/lru_g" tests/corpus/lru/dump.gx || fail "build"
. tests/corpus/rustlib.sh
ports=$tmp/lru_g
[ -z "$rustbin" ] || [ ! -x "$rustbin/lru_dump" ] || ports="$ports $rustbin/lru_dump"
python3 -I tests/corpus/ref/lrugen.py "${SEED:-1}" "${N:-600}" "$tmp/t"
n=0
same() { # ARGS...
	"$tmp/lru_go" "$@" > "$tmp/go.out" || fail "the original: status $?"
	for p in $ports; do
		"$p" "$@" > "$tmp/p.out" 2>&1 || fail "$(basename "$p") $*: $(tail -n 3 "$tmp/p.out")"
		cmp -s "$tmp/go.out" "$tmp/p.out" || {
			diff "$tmp/go.out" "$tmp/p.out" | head -n 10 | cut -c1-200 >&2
			fail "$(basename "$p") $* (SEED=${SEED:-1}) differs from the original"
		}
		n=$((n + 1))
	done
}
for f in "$tmp"/t/*.script; do
	same "$f"
done
if [ "${BENCH:-1}" != 0 ]; then
	same bench 200000 500 1000
	same bench 20000 0 3000
fi
echo "corpus lru: ok ($n differential runs, $(ls "$tmp/t" | wc -l) scripts)"
