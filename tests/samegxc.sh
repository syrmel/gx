#!/bin/sh
# tests/samegxc.sh OLD NEW [DIR]: two gxc binaries say and write the same of
# every .gx file of the tree (or under DIR: generated programs), plain and -P:
# exit status, messages and C. The proof that a change meant to change nothing
# changes nothing.
set -eu
{ [ $# = 2 ] || [ $# = 3 ]; } && [ -x "$1" ] && [ -x "$2" ] || { echo "usage: tests/samegxc.sh OLD NEW [DIR]" >&2; exit 2; }
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
export GX_ROOT=${GX_ROOT:-$(pwd)}
n=0 bad=0
if [ $# = 3 ]; then
	files=$(find "$3" -name '*.gx' | sort)
else
	files=$(git ls-files '*.gx')
fi
for f in $files; do
	for mode in "" -P; do
		# shellcheck disable=SC2086
		if "$1" $mode "$f" > "$tmp/a.c" 2> "$tmp/a.err"; then a=0; else a=$?; fi
		# shellcheck disable=SC2086
		if "$2" $mode "$f" > "$tmp/b.c" 2> "$tmp/b.err"; then b=0; else b=$?; fi
		if [ "$a" != "$b" ] || ! cmp -s "$tmp/a.err" "$tmp/b.err" || ! cmp -s "$tmp/a.c" "$tmp/b.c"; then
			echo "differs: $mode $f (exit $a, $b)"
			bad=$((bad + 1))
		fi
	done
	n=$((n + 1))
done
[ "$n" -gt 0 ] || { echo "FAIL: samegxc: no .gx files" >&2; exit 1; }
[ "$bad" = 0 ] || { echo "FAIL: samegxc: $bad differences" >&2; exit 1; }
echo "samegxc: ok ($n files, plain and -P)"
