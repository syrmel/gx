#!/bin/sh
# gxc -w: tests/wait/*.gx against their .w (whether each function may wait,
# and the chain to the first wait). Honours GXC.
set -eu
bin=${GXC:-./gxc}
fail=0
for f in tests/wait/*.gx; do
	if ! "$bin" -w "$f" 2> /dev/null | diff -u "${f%.gx}.w" - > /dev/null; then
		echo "FAIL: gxc -w $f" >&2
		"$bin" -w "$f" 2> /dev/null | diff -u "${f%.gx}.w" - >&2 || true
		fail=1
	fi
done
[ $fail = 0 ] && echo "wait: ok"
exit $fail
