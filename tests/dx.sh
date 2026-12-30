#!/bin/sh
# make check-dx [V=1]: the least-surprise suite (tests/dx/README.md).
# Each tests/dx/NAME.gx says, in comments, what a reader of
# docs/CONCEPTS.md expects: '// want error' at the end of each line that
# should be refused, else '// out: TEXT' lines, its output. The answer
# is compared with gxc's: errors by line (warnings ignored), output,
# and whether any diagnostic says "const" (never wanted: under the marks
# a developer doesn't write it). A program whose
# answer differs is listed in tests/dx/known with its item;
# one that differs and isn't listed fails, and so does one listed that
# now gives the wanted answer (take it off the list).
set -eu
GXC=${GXC:-$(pwd)/gxc}
dir=tests/dx
known=$dir/known
[ -x "$GXC" ] || { echo "FAIL: dx: no gxc at $GXC" >&2; exit 1; }
[ -f "$known" ] || { echo "FAIL: dx: no $known" >&2; exit 1; }
tmp=$(mktemp -d)
t=${TMPDIR:-/tmp} # macOS ends it in /
case $tmp in /tmp/*|"${t%/}"/*) ;; *) echo "FAIL: dx: odd mktemp dir $tmp" >&2; exit 1 ;; esac
trap 'rm -rf "$tmp"' EXIT
trap 'exit 1' HUP INT PIPE TERM # (the EXIT trap then runs: | head doesn't leave $tmp behind)

want() {
	if grep -q '// want error$' "$1"; then
		echo refused
		grep -n '// want error$' "$1" | sed 's/^\([0-9]*\):.*/error \1/'
	else
		echo ok
		sed -n 's|^// out: |out: |p' "$1"
	fi
}

got() {
	b=$2
	if "$GXC" "$1" > "$tmp/$b.c" 2> "$tmp/$b.err"; then
		echo ok
		libs=$(head -1 "$tmp/$b.c" | sed -n 's|^/\* gx-link: *\(.*\) \*/$|\1|p')
		# shellcheck disable=SC2086 # libs: words
		cc -std=c11 -O1 -w -o "$tmp/$b" "$tmp/$b.c" $libs -lm || { echo "cc failed"; return 0; }
		st=0
		timeout 10 "$tmp/$b" > "$tmp/$b.out" 2>&1 || st=$?
		sed 's/^/out: /' "$tmp/$b.out"
		[ "$st" = 0 ] || echo "exit $st"
	else
		echo refused
		sed -n 's/^[^:]*:\([0-9]*\):[0-9]*: error: .*/\1/p' "$tmp/$b.err" | sort -n -u | sed 's/^/error /'
	fi
	if grep -q 'const' "$tmp/$b.err"; then echo 'says const'; fi
}

n=0 nk=0 bad=0
for f in "$dir"/*.gx; do
	b=$(basename "$f" .gx)
	n=$((n + 1))
	want "$f" > "$tmp/$b.want"
	got "$f" "$b" > "$tmp/$b.got"
	item=$(awk -v b="$b" '$1 == b { print $2 }' "$known")
	if cmp -s "$tmp/$b.want" "$tmp/$b.got"; then
		if [ -n "$item" ]; then
			echo "FAIL: dx: $b now gives the wanted answer: take it off $known" >&2
			bad=$((bad + 1))
		fi
	elif [ -n "$item" ]; then
		nk=$((nk + 1))
		echo "$item" >> "$tmp/items"
		if [ "${V:-}" = 1 ]; then
			echo "== $b (known, item $item)"
			diff "$tmp/$b.want" "$tmp/$b.got" | sed -n 's/^[<>] /&/p' || true
		fi
	else
		echo "FAIL: dx: $b: not what a reader expects (< wanted, > gxc):" >&2
		diff "$tmp/$b.want" "$tmp/$b.got" | sed -n 's/^[<>] /&/p' >&2 || true
		bad=$((bad + 1))
	fi
done
[ "$n" -gt 0 ] || { echo "FAIL: dx: no programs in $dir" >&2; exit 1; }
for b in $(awk '!/^#/ && NF { print $1 }' "$known"); do
	[ -f "$dir/$b.gx" ] || { echo "FAIL: dx: $known lists $b, which isn't in $dir" >&2; bad=$((bad + 1)); }
done
[ "$bad" = 0 ] || exit 1
by=
[ ! -f "$tmp/items" ] || by=$(tr ',' '\n' < "$tmp/items" | sort | uniq -c | awk '{ printf " %s:%s", $2, $1 }')
echo "check-dx: ok ($n programs, $nk known to differ; by item:${by:- none})"
