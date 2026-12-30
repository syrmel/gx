#!/bin/sh
# usage: tests/provrace.sh   (in make check-corpus; honours GXC)
# The race programs (tests/race/README.md) with their G sides built by gxc -P
# and run with GX_POOL_DEBUG, at small sizes: provenance checks, and uses of a
# freed pool, on programs written to be fast. tests/compare.sh makes the inputs
# and requires C's output; json has no C side, so its -P build must print what
# the plain one does. A panic or a difference fails. Not here: chat (needs
# loopback and thousands of files; check-chat runs it, without -P). Sizes are
# fixed: change them here (book under pool debug: 20,000 orders take 1.5 s,
# and ten times that many far more than ten times as long). Needs cc; python3 for json.
set -eu
tmp=$(mktemp -d) && [ -d "$tmp" ] || { echo "provrace: mktemp failed" >&2; exit 1; }
trap 'rm -rf "$tmp"' EXIT
fail() { echo "FAIL: provrace: $*" >&2; exit 1; }
export GXC=${GXC:-./gxc} GX_CACHE="$tmp/cache"
flags=${GXCFLAGS--P}

# the G programs are built by tools/gx, which must hand -P on: else this proves nothing
GXCFLAGS=$flags sh tools/gx -o "$tmp/json_p" tests/race/json.gx || fail "building json"
grep -a -q 'provenance: ' "$tmp/json_p" || fail "built without -P"

GXCFLAGS=$flags GX_POOL_DEBUG=1 LANGS="C G" RUNS=1 \
	ONLY="trees nbody fannkuch spectral wordfreq 1brc book" \
	DEPTH=12 NBODY=200000 FANNKUCH=9 SPECTRAL=500 WORDS=200000 ROWS=200000 ORDERS=20000 \
	sh tests/compare.sh > "$tmp/log" 2>&1 || { cat "$tmp/log" >&2; fail "the race programs"; }

if command -v python3 > /dev/null; then
	GXCFLAGS= sh tools/gx -o "$tmp/json" tests/race/json.gx || fail "building plain json"
	python3 -I tests/race/jsongen.py 2000 > "$tmp/doc.json"
	"$tmp/json" "$tmp/doc.json" 3 > "$tmp/want" || fail "json, built plain"
	[ -s "$tmp/want" ] || fail "json printed nothing"
	GX_POOL_DEBUG=1 "$tmp/json_p" "$tmp/doc.json" 3 > "$tmp/got" || fail "json under -P"
	cmp -s "$tmp/want" "$tmp/got" || fail "json under -P prints something else"
else
	sh tests/skip.sh python3 "provrace json needs python3" || exit 1
fi
echo "provrace: ok (the race programs under -P)"
