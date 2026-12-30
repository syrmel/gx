#!/bin/sh
# Every way out of an arena gives a map's tables and entry blocks back:
# tests/run/mappool.gx, one path at a time (normal end, break, continue,
# return, an error, nested pools, lift, slab, a task's end, a pool in a
# task, parallel's adopted arenas). Each runs N times under GX_MAX_MEMORY=1M,
# so a table that is not freed is a panic, and must end holding no more than
# the program's own arena (GX_STATS): that catches a cleanup that is not run, but
# not a free missed inside it (the counters are subtracted either way); the
# sanitizer leg below does. Then a map and a slab under churn in a
# pool that lives for the whole run (mappoolchurn.gx). Then, if a compiler builds with
# AddressSanitizer, the same paths under it with leak detection: a table
# left behind is a leak report. Honours GXC and CC.
set -eu
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
export GXC=${GXC:-./gxc} GX_CACHE="$tmp/cache"
fail() { echo "FAIL: mappool: $*" >&2; exit 1; }
sh tools/gx -o "$tmp/mappool" tests/run/mappool.gx

# path N expected-output-total
paths='normal 20000 800000
break 20000 800000
continue 20000 810000
return 20000 800000
error 20000 20000
nested 20000 2400000
nested-return 20000 1600000
lift 20000 800000
slab 20000 400000
task 20000 800000
task-pool 20000 1600000
parallel 2000 320000'

echo "$paths" | while read -r path n want; do
	got=$(GX_MAX_MEMORY=1M GX_STATS=1 "$tmp/mappool" "$path" "$n" 2> "$tmp/err") ||
		fail "$path: status $? ($(head -n 1 "$tmp/err"))"
	[ "$got" = "ok $path $want" ] || fail "$path: output '$got', want 'ok $path $want'"
	# "gx: memory: peak 12.2 KB in arenas and owners, 2.0 KB at exit; ..."
	kb=$(sed -nE 's/.*owners, ([0-9.]*) (KB|MB|B) at exit.*/\1 \2/p' "$tmp/err" |
		awk '{ print int($2 == "MB" ? $1 * 1024 : $2 == "B" ? $1 / 1024 : $1) }')
	[ -n "$kb" ] || fail "$path: no memory line in: $(cat "$tmp/err")"
	[ "$kb" -le 16 ] || fail "$path: ${kb} KB held at exit (a table or block not freed?)"
done

# a pool that lives for the whole run, its map and slab under churn: the
# arena's chunks must not grow with the rounds (tests/run/mappoolchurn.gx
# prints it), and the run fits in 2 MB
sh tools/gx -o "$tmp/churn" tests/run/mappoolchurn.gx
[ "$(GX_MAX_MEMORY=2M "$tmp/churn")" = "$(cat tests/run/mappoolchurn.out)" ] ||
	fail "churn in a long-lived pool: output, or over 2 MB"

# under AddressSanitizer: a leak is a report and a nonzero status
leaks=1 # Apple's AddressSanitizer has no leak check, and aborts if asked for one
[ "$(uname)" != Darwin ] || leaks=0
if sh tools/gx -san -o "$tmp/mappool_san" tests/run/mappool.gx 2> "$tmp/san.err"; then
	# (and with frames on the real stack, macOS's default: a task's reused stack must be clean)
	echo "$paths" | while read -r path n _; do
		n=$((n / 100))
		for uar in 1 0; do
			ASAN_OPTIONS=detect_leaks=$leaks:detect_stack_use_after_return=$uar "$tmp/mappool_san" "$path" "$n" > /dev/null 2> "$tmp/err" ||
				fail "$path under AddressSanitizer (use_after_return=$uar): $(head -n 30 "$tmp/err")"
		done
	done
else
	sh tests/skip.sh asan "mappool under AddressSanitizer (no build: $(head -n 1 "$tmp/san.err"))" || exit 1
fi
echo "mappool: ok"
