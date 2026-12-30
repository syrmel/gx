#!/bin/sh
# gxc -j: tests/store/*.gx against their .j (every store of the program, the
# judgment's two depths and its verdict; a program that is refused keeps its
# list). Honours GXC.
set -eu
bin=${GXC:-./gxc}
fail=0 n=0
for f in tests/store/*.gx; do
	n=$((n + 1))
	if ! "$bin" -j "$f" 2> /dev/null | diff -u "${f%.gx}.j" - > /dev/null; then
		echo "FAIL: gxc -j $f" >&2
		"$bin" -j "$f" 2> /dev/null | diff -u "${f%.gx}.j" - >&2 || true
		fail=1
	fi
done
[ $fail = 0 ] && echo "stores: ok ($n programs)"
exit $fail
