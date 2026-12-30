#!/bin/sh
# outyet.gx against outyet itself (golang/example, a Go web service that polls
# a repository): the original built by go from the fetched source, with its
# base URL made a flag, and the ports, each run through the same scenarios
# (ref/outyet_check.py): the original's two tests (404 is no, 200 is yes, the
# poller stops), redirects and their limit, failing polls, other methods and
# paths, and generated -version strings for the page's escaping. The original's
# own tests run too. Fetched by tests/corpus/fetch.sh into $CORPUS_DIR
# (default $TMPDIR/corpus-src); without it, or without go or python3, this
# says SKIPPED. Honours GXC; N (generated versions, 60) and SEEDS ("1 2").
set -eu
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
export GXC=${GXC:-./gxc} GX_CACHE="$tmp/cache"
fail() { echo "FAIL: corpus outyet: $*" >&2; exit 1; }
skip() { cause=$1; shift; exec sh tests/skip.sh "$cause" "corpus outyet: $*"; }
command -v go > /dev/null || skip go "no go"
command -v python3 > /dev/null || skip python3 "no python3"
src=${CORPUS_DIR:-${TMPDIR:-/tmp}/corpus-src}
sh tests/corpus/fetch.sh "$src" > "$tmp/fetch.out" 2>&1 || {
	rc=$?
	cat "$tmp/fetch.out" >&2
	[ "$rc" = 3 ] || exit 1 # a changed pinned file is a failure; only no network is a skip
	skip network "the originals are not available (tests/corpus/fetch.sh needs the network once)"
}
orig=$src/outyet/outyet
export GOTOOLCHAIN=local GOPROXY=off GOFLAGS=-mod=mod
mkdir "$tmp/go" "$tmp/gotest"
printf 'module outyet\n\ngo 1.21\n' > "$tmp/go/go.mod"
cp "$tmp/go/go.mod" "$tmp/gotest/"
cp "$orig/main.go" "$orig/main_test.go" "$tmp/gotest/"
(cd "$tmp/gotest" && go test > "$tmp/gotest.out" 2>&1) || { cat "$tmp/gotest.out" >&2; fail "the original's tests"; }
sh tests/corpus/gooutyet.sh "$orig/main.go" "$tmp/go/main.go" || fail "patching the original"
(cd "$tmp/go" && go build -o "$tmp/outyet_go" .) || fail "go build"
sh tools/gx -o "$tmp/outyet_g" tests/corpus/outyet/outyet.gx || fail "build"
. tests/corpus/rustlib.sh
set -- "go=$tmp/outyet_go" "g=$tmp/outyet_g"
[ -z "$rustbin" ] || set -- "$@" "rust=$rustbin/outyet"
for seed in ${SEEDS:-1 2}; do
	timeout 600 python3 -I tests/corpus/ref/outyet_check.py "$seed" "${N:-60}" "$@" > "$tmp/out" 2>&1 || {
		cat "$tmp/out" >&2
		fail "seed $seed"
	}
done
echo "corpus outyet: ok ($(cat "$tmp/out"), seeds ${SEEDS:-1 2})"
