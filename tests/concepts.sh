#!/bin/sh
# make check-concepts [UPDATE=1]: the answer key of the concepts quiz
# (tests/concepts/README.md). Each tests/concepts/pNN.gx is compiled and,
# if accepted, run; what a reader of docs/CONCEPTS.md is asked to predict
# (accepted or refused and where, warnings, output, which functions
# allocate in their caller's arena) is compared with tests/concepts/expected.
# A difference means the language moved under the quiz: check CONCEPTS.md
# still predicts the new answer, then UPDATE=1 rewrites the key.
set -eu
GXC=${GXC:-$(pwd)/gxc}
dir=tests/concepts
[ -x "$GXC" ] || { echo "FAIL: concepts: no gxc at $GXC" >&2; exit 1; }
[ -f "$dir/expected" ] || [ "${UPDATE:-}" = 1 ] || { echo "FAIL: concepts: no $dir/expected" >&2; exit 1; }
tmp=$(mktemp -d)
t=${TMPDIR:-/tmp} # macOS ends it in /
case $tmp in /tmp/*|"${t%/}"/*) ;; *) echo "FAIL: concepts: odd mktemp dir $tmp" >&2; exit 1 ;; esac
trap 'rm -rf "$tmp"' EXIT
n=0
for f in "$dir"/p*.gx; do
	b=$(basename "$f" .gx)
	n=$((n + 1))
	echo "== $b"
	# diagnostics as kind and line only: wording may change, the answer not
	if "$GXC" "$f" > "$tmp/$b.c" 2> "$tmp/$b.err"; then
		echo ok
		sed -n 's/^[^:]*:\([0-9]*\):[0-9]*: warning: .*/warning \1/p' "$tmp/$b.err"
		libs=$(head -1 "$tmp/$b.c" | sed -n 's|^/\* gx-link: *\(.*\) \*/$|\1|p')
		# shellcheck disable=SC2086 # libs: words
		cc -std=c11 -O1 -w -o "$tmp/$b" "$tmp/$b.c" $libs -lm || { echo "FAIL: concepts: $b: cc" >&2; exit 1; }
		st=0
		timeout 10 "$tmp/$b" > "$tmp/$b.out" 2>&1 || st=$?
		[ "$st" = 0 ] || echo "exit $st"
		sed 's/^/out: /' "$tmp/$b.out"
		"$GXC" -a "$f" 2> /dev/null | sed -n 's/^[^:]*:[0-9]*: \([a-z_0-9]*\): allocates in its caller.s arena$/alloc \1 yes/p
			s/^[^:]*:[0-9]*: \([a-z_0-9]*\): allocates nothing in its caller.s arena$/alloc \1 no/p'
	else
		echo refused
		sed -nE 's/^[^:]*:([0-9]*):[0-9]*: (error|warning): .*/\2 \1/p' "$tmp/$b.err"
	fi
done > "$tmp/got"
[ "$n" -gt 0 ] || { echo "FAIL: concepts: no programs in $dir" >&2; exit 1; }
if [ "${UPDATE:-}" = 1 ]; then
	cp "$tmp/got" "$dir/expected"
	echo "check-concepts: $n programs, key rewritten ($dir/expected)"
	exit 0
fi
if ! diff -u "$dir/expected" "$tmp/got"; then
	echo "FAIL: concepts: the answers above moved (- the key, + now); see tests/concepts/README.md" >&2
	exit 1
fi
echo "check-concepts: ok ($n programs)"
