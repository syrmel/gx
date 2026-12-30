#!/bin/sh
# usage: tests/run.sh [-u]    -u blesses current output as golden (review the diff first)
# Stage dirs map to gxc flags. *_fail.gx must fail; its stderr is the golden (.err).
# *_warn.gx must pass; its stderr (the warnings) is the golden (.err).
# tests/allocs: gxc -a, where each function allocates in its caller's arena.
# tests/cbound: gxc -u, every crossing into C.
set -eu
bin=${GXC:-./gxc}
update=0
if [ "${1:-}" = -u ]; then update=1; fi
pass=0
fail=0
. tests/lib.sh

for stage in lex:-t:tok parse:-p:ast check:-c:typed allocs:-a:allocs cbound:-u:cbound; do
	dir=${stage%%:*}
	rest=${stage#*:}
	flag=${rest%%:*}
	ext=${rest#*:}
	for src in tests/"$dir"/*.gx; do
		[ -e "$src" ] || continue
		case $src in
		*_fail.gx)
			if got=$("$bin" "$flag" "$src" 2>&1 >/dev/null); then
				echo "FAIL (should have errored): $src"
				fail=$((fail + 1))
			else
				check "$src" "${src%.gx}.err" "$got"
			fi ;;
		*_warn.gx)
			if got=$("$bin" "$flag" "$src" 2>&1 >/dev/null); then
				check "$src" "${src%.gx}.err" "$got"
			else
				echo "FAIL (exit status): $src"
				fail=$((fail + 1))
			fi ;;
		*)
			if got=$("$bin" "$flag" "$src"); then
				check "$src" "${src%.gx}.$ext" "$got"
			else
				echo "FAIL (exit status): $src"
				fail=$((fail + 1))
			fi ;;
		esac
	done
done
echo "pass=$pass fail=$fail"
[ "$fail" -eq 0 ]
