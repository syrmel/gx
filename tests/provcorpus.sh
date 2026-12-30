#!/bin/sh
# tests/provcorpus.sh: the corpus drivers again, their G programs built with
# gxc -P: provenance checks on real programs. A panic fails the driver.
# With GX_POOL_DEBUG, so a use of a pool already freed panics too; except
# lru's two benchmark runs, which pass 400 s with it (every freed pool is kept
# and walked): lru runs once as it is without, then its scripts with.
# Honours GXC; the drivers' own settings and SKIPPED rules.
# The drivers run side by side (PROVJOBS at a time, default the processors),
# each one's output printed when it ends.
set -eu
. tests/lib.sh
# a worker: one driver, its output whole at its end; $PROVTMP/NAME.ok if it passed
if [ "${1:-}" = --one ]; then
	p=$2 log=$PROVTMP/$2.log
	case $p in # set means on, even empty: lru's first run gets none
	lru) unset GX_POOL_DEBUG; f=lru ;;
	lru-pool) export GX_POOL_DEBUG=1 BENCH=0; f=lru ;;
	*) export GX_POOL_DEBUG=1; f=$p ;;
	esac
	if sh "tests/corpus/$f.sh" > "$log" 2>&1; then
		: > "$PROVTMP/$p.ok"
	else
		echo "FAIL: provcorpus: $p under -P" >> "$log"
	fi
	cat "$log"
	exit 0
fi
tmp=$(mktemp -d) && [ -d "$tmp" ] || { echo "provcorpus: mktemp failed" >&2; exit 1; }
trap 'rm -rf "$tmp"' EXIT
export GXC=${GXC:-./gxc} GXCFLAGS=-P
# the drivers build with tools/gx, which must hand -P on: else this proves nothing
GX_CACHE="$tmp/cache" sh tools/gx -o "$tmp/probe" tests/corpus/jsmn/dump.gx ||
	{ echo "FAIL: provcorpus: probe build" >&2; exit 1; }
grep -a -q 'provenance: ' "$tmp/probe" || { echo "FAIL: provcorpus: built without -P" >&2; exit 1; }
drivers="picohttpparser outyet microtar lru lru-pool tinyexpr nl fold paste inih jsmn"
export PROVTMP="$tmp"
printf '%s\n' $drivers | xargs -P "${PROVJOBS:-$(njobs)}" -n 1 sh "$0" --one || true # a worker that died: below
for p in $drivers; do
	[ -e "$tmp/$p.ok" ] || { echo "FAIL: provcorpus: $p under -P did not pass (above)" >&2; exit 1; }
done
skipped=$(cat "$tmp"/*.log | grep -c '^SKIPPED' || true) # (allowed skips only: others fail in their driver)
echo "provcorpus: ok (the corpus drivers under -P$([ "$skipped" = 0 ] || echo "; $skipped skips among them: some drivers did not run"))"
