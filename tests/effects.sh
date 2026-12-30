#!/bin/sh
# gxc -e: tests/effects/*.gx against their .e (whether each function is pure,
# or the chain to its first effect). Honours GXC.
set -eu
bin=${GXC:-./gxc}
fail=0
for f in tests/effects/*.gx; do
	if ! "$bin" -e "$f" 2> /dev/null | diff -u "${f%.gx}.e" - > /dev/null; then
		echo "FAIL: gxc -e $f" >&2
		"$bin" -e "$f" 2> /dev/null | diff -u "${f%.gx}.e" - >&2 || true
		fail=1
	fi
done
[ $fail = 0 ] && echo "effects: ok"
exit $fail
