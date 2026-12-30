#!/bin/sh
# make check-asan (in check-clang): tests/asan/*.gx built with
# AddressSanitizer. NAME_asan.gx must be stopped by it (an error report,
# exit not 0): a C block overrunning one arena object into the next, which
# the redzones gxc leaves between arena objects under ASan catch. The
# others must run clean and print NAME.out. Uses ASAN_CC, else clang, else
# cc, if it can build with -fsanitize=address; else says SKIPPED.
set -eu
. tests/lib.sh
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
GXC=${GXC:-./gxc}
flags="-std=c11 -g -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer"
cc=
for c in "${ASAN_CC:-}" clang cc; do
	[ -n "$c" ] && command -v "$c" > /dev/null || continue
	echo 'int main(void) { return 0; }' > "$tmp/t.c"
	if $c $flags -o "$tmp/t" "$tmp/t.c" 2> /dev/null && "$tmp/t"; then
		cc=$c
		break
	fi
done
[ -n "$cc" ] || exec sh tests/skip.sh asan "no compiler builds with -fsanitize=address"
fail=0
n=0
for f in tests/asan/*.gx; do
	n=$((n + 1))
	b=$(basename "$f" .gx)
	"$GXC" -o "$tmp/$b.c" "$f"
	libs=$(sed -n '1s|^/\* gx-link:\(.*\) \*/$|\1|p' "$tmp/$b.c")
	# shellcheck disable=SC2086
	$cc $flags -o "$tmp/$b" "$tmp/$b.c" $libs
	st=0
	lim "$tmp/$b" > "$tmp/$b.out" 2> "$tmp/$b.err" || st=$?
	case $b in
	*_asan)
		if [ "$st" = 0 ] || ! grep -q 'ERROR: AddressSanitizer' "$tmp/$b.err"; then
			echo "FAIL: asan: $f ran through (status $st): ASan didn't stop it" >&2
			fail=$((fail + 1))
		fi ;;
	*)
		if [ "$st" != 0 ]; then
			echo "FAIL: asan: $f (status $st)" >&2
			head -20 "$tmp/$b.err" >&2
			fail=$((fail + 1))
		elif ! diff -u "tests/asan/$b.out" "$tmp/$b.out" > "$tmp/diff"; then
			echo "FAIL: asan: $f's output" >&2
			head -20 "$tmp/diff" >&2
			fail=$((fail + 1))
		fi ;;
	esac
done
[ "$fail" = 0 ] || exit 1
echo "asan: $n programs ok ($cc)"
