#!/bin/sh
# usage: tests/markup.sh FILE   (honours GXC)
# Puts a generated program under the marks, in place: its slices that grow
# become lists (tests/listadd.py) and the marks the checker's notes ask for
# are written (gx fix -u), in turns, until neither changes anything. What
# is left refused (an escape, not a missing mark) stays refused. For the
# fuzzers whose generators write programs without marks (tools/fuzz.gx);
# a generator that writes the marks itself needs none of this.
set -eu
here=$(cd "$(dirname "$0")/.." && pwd)
gxc=$(cd "$(dirname "${GXC:-$here/gxc}")" && pwd)/$(basename "${GXC:-$here/gxc}")
f=$1
[ -f "$f" ] || { echo "markup: no file $f" >&2; exit 1; }
dir=$(dirname "$f")
b=$(basename "$f")
i=0
while [ $i -lt 4 ]; do
	before=$(cksum < "$f")
	python3 -I "$here/tests/listadd.py" "$dir" "$gxc" "$b" > /dev/null 2>&1 || true
	(cd "$dir" && GXC=$gxc sh "$here/tools/gx" fix -u "$b" > /dev/null 2>&1) || true
	[ "$(cksum < "$f")" != "$before" ] || break
	i=$((i + 1))
done
