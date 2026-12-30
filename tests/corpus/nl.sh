#!/bin/sh
# nl.gx against the oracle (ref/nl_ref.c: the logic of toybox's nl.c): the same
# arguments and inputs, stdout, stderr and status compared. Honours GXC and CC.
set -eu
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
export GXC=${GXC:-./gxc} GX_CACHE="$tmp/cache"
cc=${CC:-cc}
fail() { echo "FAIL: corpus nl: $*" >&2; exit 1; }
mkdir "$tmp/g" "$tmp/c"
sh tools/gx -o "$tmp/g/nl" tests/corpus/nl.gx || fail "build"
$cc -O2 -Wall -Wextra -o "$tmp/c/nl" tests/corpus/ref/nl_ref.c || fail "oracle build"
. tests/corpus/rustlib.sh
ports=g
[ -z "$rustbin" ] || { mkdir "$tmp/r"; cp "$rustbin/nl" "$tmp/r/"; ports="g r"; }
cd "$tmp"
printf 'alpha\n\nbeta\n\n\ngamma\n\n\n\ndelta\n  \nepsilon\n' > a.txt
printf 'one\ntwo\n\n\nthree' > b.txt # no newline at the end
printf '\n\nx\n' > c.txt
: > empty.txt
printf 'abc\nabd\nxyz\n\nabab\nfoo bar\n' > d.txt
printf 'ab\000cd\n\000\nx\n' > nul.txt # the original's lines are C strings
n=0
run() { # args... (inputs are named in the args)
	n=$((n + 1))
	rm -f c.rc g.rc r.rc
	c/nl "$@" > c.out 2> c.err0 < a.txt || echo $? > c.rc
	[ -f c.rc ] || echo 0 > c.rc
	sed 's|^[^:]*nl: |nl: |' c.err0 > c.err # the program's name differs by directory
	for l in $ports; do
		$l/nl "$@" > $l.out 2> $l.err0 < a.txt || echo $? > $l.rc
		[ -f $l.rc ] || echo 0 > $l.rc
		sed 's|^[^:]*nl: |nl: |' $l.err0 > $l.err
		cmp -s c.out $l.out || fail "$l: stdout differs: nl $*"
		cmp -s c.rc $l.rc || fail "$l: status differs: nl $* ($(cat c.rc) against $(cat $l.rc))"
		cmp -s c.err $l.err || fail "$l: stderr differs: nl $*: $(cat c.err) / $(cat $l.err)"
	done
}
for opts in "" "-ba" "-bn" "-bt" "-bpa" "-bp^[a-d]" "-bpab\\|xy" "-E -bp(ab|xy)" "-E -bp^[ab]+" "-w3" "-w10" "-w0" "-nln" "-nrz" "-nrn" \
	"-s:" "-s::" "-v5" "-v-3" "-v-3 -nrz" "-v-300 -w3 -nrz" "-l2 -ba" "-l1 -ba" "-l3 -ba" "-l2 -bt" "-l2 -bpa" "-ba -l2 -nln -w4 -s|" \
	"-nxx" "-bp[" "-bx" "-b" "-bp" "-v" "-wx" "-w-1"; do
	for inp in "a.txt" "a.txt b.txt" "b.txt c.txt a.txt" "d.txt" "empty.txt" "- a.txt" "nosuch.txt a.txt"; do
		# shellcheck disable=SC2086
		run $opts $inp
	done
done
# a line ends at its NUL; no width and no separator still pads with a space
for opts in -ba -bt "-bpc" "-bp^ab" "-ba -l2"; do
	# shellcheck disable=SC2086
	run $opts nul.txt a.txt
done
for inp in a.txt c.txt nul.txt; do
	run -w0 -s "" "$inp"
	run -w0 -s "" -ba "$inp"
done
echo "corpus nl: ok ($n runs; $ports)"
