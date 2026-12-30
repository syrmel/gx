#!/bin/sh
# gx fix (tools/gx): each tests/fix/NAME.gx with a NAME.want is fixed in a
# copy (gx fix -u), which must equal the .want and compile; one without a
# .want must make gx fix fail and leave the copy as it was.
set -eu
GXC=${GXC:-$(pwd)/gxc}
tmp=$(mktemp -d)
t=${TMPDIR:-/tmp} # macOS ends it in /
case $tmp in /tmp/*|"${t%/}"/*) ;; *) echo "FAIL: gxfix: odd mktemp dir $tmp" >&2; exit 1 ;; esac
trap 'rm -rf "$tmp"' EXIT
trap 'exit 1' HUP INT PIPE TERM
n=0
for f in tests/fix/*.gx; do
	b=$(basename "$f" .gx)
	n=$((n + 1))
	cp "$f" "$tmp/$b.gx"
	if [ -f "tests/fix/$b.want" ]; then
		(cd "$tmp" && GXC=$GXC sh "$OLDPWD/tools/gx" fix -u "$b.gx" > /dev/null 2> "$b.log") ||
			{ cat "$tmp/$b.log" >&2; echo "FAIL: gxfix: $b: gx fix failed" >&2; exit 1; }
		diff -u "tests/fix/$b.want" "$tmp/$b.gx" || { echo "FAIL: gxfix: $b: not as wanted" >&2; exit 1; }
		"$GXC" "$tmp/$b.gx" > /dev/null || { echo "FAIL: gxfix: $b: fixed, but doesn't compile" >&2; exit 1; }
	else
		if (cd "$tmp" && GXC=$GXC sh "$OLDPWD/tools/gx" fix -u "$b.gx" > /dev/null 2>&1); then
			echo "FAIL: gxfix: $b: gx fix succeeded on an error that isn't a mark" >&2; exit 1
		fi
		cmp -s "$f" "$tmp/$b.gx" || { echo "FAIL: gxfix: $b: gx fix changed it" >&2; exit 1; }
	fi
done
echo "gxfix: ok ($n programs)"
