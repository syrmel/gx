#!/bin/sh
# paste.gx against the oracle (ref/paste_ref.c: the logic of toybox's paste.c):
# the same arguments and inputs, stdout, stderr and status compared. Honours
# GXC and CC. The Rust port (rust/) goes through the same runs.
set -eu
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
export GXC=${GXC:-./gxc} GX_CACHE="$tmp/cache"
cc=${CC:-cc}
fail() { echo "FAIL: corpus paste: $*" >&2; exit 1; }
mkdir "$tmp/g" "$tmp/c"
sh tools/gx -o "$tmp/g/paste" tests/corpus/paste.gx || fail "build"
$cc -O2 -Wall -Wextra -o "$tmp/c/paste" tests/corpus/ref/paste_ref.c || fail "oracle build"
. tests/corpus/rustlib.sh
ports=g
[ -z "$rustbin" ] || { mkdir "$tmp/r"; cp "$rustbin/paste" "$tmp/r/"; ports="g r"; }
cd "$tmp"
printf 'a1\na2\na3\na4\n' > a.txt
printf 'b1\nb2\n' > b.txt
printf 'c1\nc2\nc3\nc4\nc5\nc6' > c.txt # no newline at the end
: > empty.txt
printf '\n\nx\n\n' > blank.txt
printf 'caf\303\251\nna\303\257ve\n' > u.txt
printf 'nul\000in\nline\000\n' > nul.txt
n=0
run() { # inputs...: each is also fed to stdin for the "-" ones
	n=$((n + 1))
	rm -f c.rc g.rc r.rc
	c/paste "$@" > c.out 2> c.err0 < a.txt || echo $? > c.rc
	[ -f c.rc ] || echo 0 > c.rc
	sed 's|^[^:]*paste: |paste: |' c.err0 > c.err # the program's name differs by directory
	for l in $ports; do
		$l/paste "$@" > $l.out 2> $l.err0 < a.txt || echo $? > $l.rc
		[ -f $l.rc ] || echo 0 > $l.rc
		sed 's|^[^:]*paste: |paste: |' $l.err0 > $l.err
		cmp -s c.out $l.out || fail "$l: stdout differs: paste $*"
		cmp -s c.rc $l.rc || fail "$l: status differs: paste $* ($(cat c.rc) against $(cat $l.rc))"
		cmp -s c.err $l.err || fail "$l: stderr differs: paste $*: $(cat c.err) / $(cat $l.err)"
	done
}
for opts in "" "-s" "-d," "-d, -s" "-d,;" "-d,; -s" "-d:-+" "-d\\n" "-d\\t" "-d\\\\" "-d\\0" "-d\\0," "-d,\\0;" "-d\\q" "-d\\qx" "-d\\" \
	"-d ab" "-dé" "-dé|" "-d|é:" "-s -dé|" "-d\\n -s" "-d\\a\\b\\e\\f\\r\\v"; do
	for inp in "a.txt" "a.txt b.txt" "a.txt b.txt c.txt" "b.txt a.txt" "c.txt a.txt b.txt" "empty.txt a.txt" "a.txt empty.txt b.txt" "empty.txt" "empty.txt empty.txt" \
		"blank.txt a.txt" "u.txt a.txt" "nul.txt a.txt" "- a.txt" "- -" "a.txt - b.txt" "" "nosuch.txt a.txt" "a.txt nosuch.txt"; do
		# shellcheck disable=SC2086
		run $opts $inp
	done
done
# delimiters that are not UTF-8 are bytes
# (past U+10FFFF is left out: glibc decodes it, musl and the ports do not)
for bad in '\300\200' '\340\200\200' '\355\240\200' '\370\200' '\377,' 'a\303'; do
	# shellcheck disable=SC2059 # the escapes are the point
	d=$(printf "$bad")
	run -d "$d" a.txt b.txt a.txt c.txt
	run -s -d "$d" a.txt c.txt
done
echo "corpus paste: ok ($n runs; $ports)"
