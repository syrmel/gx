#!/bin/sh
# fold.gx against the oracle (ref/fold_ref.c: the logic of toybox's fold.c,
# every FILE read once): the same arguments and inputs, stdout, stderr and
# status compared. Honours GXC and CC.
set -eu
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
export GXC=${GXC:-./gxc} GX_CACHE="$tmp/cache"
cc=${CC:-cc}
fail() { echo "FAIL: corpus fold: $*" >&2; exit 1; }
mkdir "$tmp/g" "$tmp/c"
sh tools/gx -o "$tmp/g/fold" tests/corpus/fold.gx || fail "build"
$cc -O2 -Wall -Wextra -o "$tmp/c/fold" tests/corpus/ref/fold_ref.c || fail "oracle build"
. tests/corpus/rustlib.sh
ports=g
[ -z "$rustbin" ] || { mkdir "$tmp/r"; cp "$rustbin/fold" "$tmp/r/"; ports="g r"; }
cd "$tmp"
printf 'The quick brown fox jumps over the lazy dog and keeps running far away\n\nshort\n' > a.txt
printf 'tab\there\tand\tthere a long line with\ttabs inside it that goes on and on\n' > b.txt
printf 'x\r\ny\rz\n\r\n\nbackspace\b\b\bs wrap here 12345678901234567890\n' > c.txt
printf 'caf\303\251 cr\303\250me br\303\273l\303\251e na\303\257ve \346\227\245\346\234\254\350\252\236\343\203\206\343\202\271\343\203\210 mixed ascii and wide \344\275\240\345\245\275\344\270\226\347\225\214 e\314\201 combining\n' > d.txt
printf 'no newline at the end of this rather long last line of the file here' > e.txt
printf 'with a NUL: abc\000def ghi and more text after it to wrap around\nnext line is fine and long enough to wrap at some width or other\n' > f.txt
printf '          leading spaces then words that are long enough   to wrap with -s at spaces   \n    \n' > g.txt
printf 'aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\n' > h.txt
: > empty.txt
# invalid UTF-8, a byte at a time as mbrtowc refuses it: overlong forms,
# a surrogate, lead bytes that are none, a cut sequence (past U+10FFFF is
# left out: glibc decodes it, musl and the ports do not)
printf 'ab\300\200cd x\300\212y \340\200\200 \355\240\200cd \370\200\200 \377 \303 end of a line to wrap\n\302\205 \303\205 aaaa \303\205 bbbb\n' > i.txt
n=0
run() {
	n=$((n + 1))
	rm -f c.rc g.rc r.rc
	c/fold "$@" > c.out 2> c.err0 < a.txt || echo $? > c.rc
	[ -f c.rc ] || echo 0 > c.rc
	sed 's|^[^:]*fold: |fold: |' c.err0 > c.err # the program's name differs by directory
	for l in $ports; do
		$l/fold "$@" > $l.out 2> $l.err0 < a.txt || echo $? > $l.rc
		[ -f $l.rc ] || echo 0 > $l.rc
		sed 's|^[^:]*fold: |fold: |' $l.err0 > $l.err
		cmp -s c.out $l.out || fail "$l: stdout differs: fold $*"
		cmp -s c.rc $l.rc || fail "$l: status differs: fold $* ($(cat c.rc) against $(cat $l.rc))"
		cmp -s c.err $l.err || fail "$l: stderr differs: fold $*: $(cat c.err) / $(cat $l.err)"
	done
}
for opts in "" "-w1" "-w2" "-w3" "-w5" "-w8" "-w10" "-w20" "-w40" "-w100" "-s" "-s -w10" "-s -w20" "-s -w5" "-b" "-b -w10" "-b -w3" "-bs -w12" \
	"-w0" "-wx" "-w-3" "-w"; do
	for inp in a.txt b.txt c.txt d.txt e.txt f.txt g.txt h.txt i.txt empty.txt "a.txt d.txt e.txt" "- b.txt" "nosuch.txt a.txt"; do
		# shellcheck disable=SC2086
		run $opts $inp
	done
done
echo "corpus fold: ok ($n runs; $ports)"
