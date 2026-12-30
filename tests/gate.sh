#!/bin/sh
# usage: tests/gate.sh NEW OLD...   (RERUN_DELAY=60, LIMIT=1.30)
# tests/regress.sh with a second look: a row that fails is measured again,
# RERUN_DELAY seconds later, and the gate fails only if that row is slow
# again (one slow spell of the machine is not a regression; an intermittent
# slowdown can get through, so both runs stay in the log). Only the failed
# benchmarks run again (RERUN_CMD, default tests/compare.sh, with its
# environment); SAVE keeps the first figures.
set -eu
[ $# -ge 2 ] || { echo "usage: gate.sh NEW OLD..." >&2; exit 2; }
rc=0
out=$(sh tests/regress.sh "$@") || rc=$?
printf '%s\n' "$out"
[ "$rc" -eq 1 ] || exit "$rc"
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
# the failed rows, "label<TAB>G or Gf"; none: regress failed for another reason
printf '%s\n' "$out" | sed -n 's/^regress: \(.*\) \(Gf*\): [0-9.]*x C.*/\1	\2/p' > "$tmp/failed"
[ -s "$tmp/failed" ] || exit 1
only=
while IFS='	' read -r label lang; do
	case $label in
	"binary trees"*) b=trees ;;
	n-body*) b=nbody ;;
	fannkuch*) b=fannkuch ;;
	spectral*) b=spectral ;;
	"word counts"*) b=wordfreq ;;
	1brc*) b=1brc ;;
	"order book"*) b=book ;;
	json*pairs) b=json ;;
	json*maps) b=json_map ;;
	"nl "*) b=nl ;;
	"fold "*) b=fold ;;
	paste*) b=paste ;;
	inih*) b=inih ;;
	jsmn*) b=jsmn ;;
	tinyexpr*) b=tinyexpr ;;
	picohttpparser*) b=pico ;;
	lru*) b=lru ;;
	microtar*) b=microtar ;;
	outyet*) b=outyet ;;
	chat*) b=chat ;;
	*) echo "FAIL: gate: no benchmark known for the row \"$label\""; exit 1 ;;
	esac
	case " $only " in *" $b "*) ;; *) only="$only${only:+ }$b" ;; esac
done < "$tmp/failed"
echo "gate: running again in ${RERUN_DELAY:-60} s: $only"
sleep "${RERUN_DELAY:-60}"
ONLY=$only SAVE=$tmp/rerun.tsv BASE= sh -c "${RERUN_CMD:-sh tests/compare.sh}" > "$tmp/rerun.md" ||
	{ echo "FAIL: gate: the rerun failed"; exit 1; }
# only the failed rows are judged again, each with its C row; all must be there
awk -F'\t' '
	FILENAME == ARGV[1] { row[$1, $2] = 1; label[$1] = 1; n++; next }
	$2 == "C" && $1 in label { print; next }
	($1, $2) in row { print; found++ }
	END { exit found != n }' "$tmp/failed" "$tmp/rerun.tsv" > "$tmp/again.tsv" ||
	{ echo "FAIL: gate: the rerun lacks a failed row"; exit 1; }
shift
sh tests/regress.sh "$tmp/again.tsv" "$@" || { echo "FAIL: gate: slow twice"; exit 1; }
echo "gate: passed on the rerun: $only (slower in the first run, above)"
