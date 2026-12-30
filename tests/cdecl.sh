#!/bin/sh
# tests/cdecl/*_fail.gx: a struct C. declaration that disagrees with C's
# (a field's size, signedness, integer or floating point, a by-value type,
# a missing field) compiles with gxc, and the C compiler refuses it, its
# message holding each line of NAME.want (FILE.gx:LINE, gxc's text; tcc
# only the first: glibc gives it a _Static_assert without the text). With
# cc, and tcc and clang where installed. Honours GXC.
set -eu
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
GXC=${GXC:-./gxc}
fail=0
n=0
for f in tests/cdecl/*_fail.gx; do
	b=$(basename "$f" .gx)
	"$GXC" -o "$tmp/$b.c" "$f" || { echo "FAIL: cdecl: gxc refused $f" >&2; fail=$((fail + 1)); continue; }
	for c in "cc -std=c11 -pedantic" tcc clang; do
		command -v "${c%% *}" > /dev/null || continue
		n=$((n + 1))
		if $c -o "$tmp/$b" "$tmp/$b.c" > "$tmp/err" 2>&1; then
			echo "FAIL: cdecl: ${c%% *} accepted $f" >&2
			fail=$((fail + 1))
			continue
		fi
		k=0
		while IFS= read -r want; do
			k=$((k + 1))
			# tcc: glibc's sys/cdefs.h replaces _Static_assert for it, without the message
			[ "$k" = 1 ] || [ "${c%% *}" != tcc ] || continue
			grep -qF -- "$want" "$tmp/err" || {
				echo "FAIL: cdecl: ${c%% *} on $f: no \"$want\" in:" >&2
				sed 's/^/  /' "$tmp/err" | head -8 >&2
				fail=$((fail + 1))
			}
		done < "tests/cdecl/$b.want"
	done
done
[ "$fail" = 0 ] || exit 1
echo "cdecl: $n refusals ok"
