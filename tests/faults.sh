#!/bin/sh
# usage: tests/faults.sh [NAME...]   (make check-faults; MAXK=30 runs per function, LIMIT=30 s)
# Fault injection: tests/faults/shim.c, an LD_PRELOAD library, fails the K-th
# call to write (EIO), read (EINTR), open (EMFILE) or malloc (NULL) in each
# program of tests/run that has no threads and exits 0 (the loop counts the
# calls first, then fails K = 1, 2, ... MAXK of them, spread over the count
# when there are more). The oracle: the program ends without a signal and
#   - exits 0 with the stdout it has without the fault (the fault was absorbed:
#     a retried read, a failed open the program handled), or
#   - exits nonzero with something new on stderr (it noticed and said so).
# A signal (a crash), a hang, a wrong result with exit 0, or a failure with
# nothing said is a find, written to fuzz-failures/fault-NAME-FUNC-K.txt.
# tests/faults/skip lists the programs left out, tests/faults/expected the
# finds reviewed as right (a program that prints the error it handles); both
# with their reasons. Needs cc. The programs are those e2e.sh runs: .in is stdin, .args the arguments.
set -u
bin=${GXC:-./gxc}
maxk=${MAXK:-30}
export LIMIT=${LIMIT:-30}
. tests/lib.sh
if [ "${1:-}" != --one ]; then
	tmp=$(mktemp -d) && [ -d "$tmp" ] || { echo "faults: mktemp failed" >&2; exit 1; }
	trap 'rm -rf "$tmp"' EXIT
	mkdir -p fuzz-failures
	cc -shared -fPIC -O1 -Wall -o "$tmp/shim.so" tests/faults/shim.c -ldl || exit 1
	export FAULT_TMP=$tmp
fi
tmp=$FAULT_TMP

# one NAME: its runs; prints a line per find and "ran N" at the end
one() {
	src=tests/run/$1.gx
	d=$tmp/$1
	mkdir -p "$d"
	args=
	[ -f "tests/run/$1.args" ] && args=$(cat "tests/run/$1.args")
	input=tests/run/$1.in
	[ -f "$input" ] || input=/dev/null
	"$bin" "$src" > "$d/p.c" 2> /dev/null || return 0
	grep -q '^#define GXR_THREADS 1' "$d/p.c" && return 0
	libs=$(sed -n '1s|^/\* gx-link:\(.*\) \*/$|\1|p' "$d/p.c")
	# shellcheck disable=SC2086
	cc -std=c11 -O1 -w -o "$d/p" "$d/p.c" $libs 2> /dev/null || return 0
	# shellcheck disable=SC2086
	if ! lim "$d/p" $args < "$input" > "$d/out0" 2> "$d/err0"; then return 0; fi
	runs=0
	for f in write read open malloc; do
		# shellcheck disable=SC2086
		FI_FUNC=$f FI_COUNT=$d/n LD_PRELOAD=$tmp/shim.so "$d/p" $args < "$input" > /dev/null 2>&1
		n=$(cat "$d/n" 2> /dev/null || echo 0)
		[ "$n" -gt 0 ] || continue
		step=$(( (n + maxk - 1) / maxk ))
		k=1
		while [ "$k" -le "$n" ]; do
			runs=$((runs + 1))
			# shellcheck disable=SC2086
			if FI_FUNC=$f FI_AT=$k LD_PRELOAD=$tmp/shim.so lim "$d/p" $args < "$input" > "$d/out" 2> "$d/err"; then st=0; else st=$?; fi
			why=
			if [ "$st" -eq 124 ] || [ "$st" -eq 137 ]; then
				why="hang"
			elif [ "$st" -ge 128 ]; then
				why="signal $((st - 128))"
			elif [ "$st" -eq 0 ]; then
				cmp -s "$d/out" "$d/out0" || why="exit 0 with a different stdout"
			elif cmp -s "$d/err" "$d/err0"; then
				why="exit $st and nothing new on stderr"
			fi
			if [ -n "$why" ] && grep -q "^$1 $f " tests/faults/expected; then
				why= # reviewed
			fi
			if [ -n "$why" ]; then
				{ echo "$1: $f call $k of $n: $why"; echo "--- stderr"; head -n 8 "$d/err"; echo "--- stdout diff"; diff "$d/out0" "$d/out" | head -n 6; } > "fuzz-failures/fault-$1-$f-$k.txt"
				echo "FIND $1: $f call $k of $n: $why"
			fi
			k=$((k + step))
		done
	done
	echo "ran $runs"
	rm -rf "$d"
}

if [ "${1:-}" = --one ]; then
	one "$2" > "$tmp/$2.log" 2>&1
	exit 0
fi
sed -n 's/^\([A-Za-z0-9_]*\) .*/\1/p' tests/faults/skip | grep -v '^#' > "$tmp/skip"
if [ $# -gt 0 ]; then names=$*; else names=$(ls tests/run/*.gx | grep -v '_panic\.gx$' | xargs -n 1 basename | sed 's/\.gx$//' |
	grep -vxF -f "$tmp/skip"); fi
echo "$names" | tr ' ' '\n' | xargs -P "$(njobs)" -n 1 sh "$0" --one || true
runs=0 finds=0
for n in $names; do
	cat "$tmp/$n.log" 2> /dev/null | grep '^FIND'
	r=$(sed -n 's/^ran //p' "$tmp/$n.log" 2> /dev/null)
	runs=$((runs + ${r:-0}))
	finds=$((finds + $(grep -c '^FIND' "$tmp/$n.log" 2> /dev/null)))
done
echo "faults: $runs runs, $finds finds"
[ "$runs" -gt 0 ] || { echo "FAIL: faults: no fault was injected" >&2; exit 1; }
[ "$finds" = 0 ]
