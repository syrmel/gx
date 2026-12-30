#!/bin/sh
# make check-gscheme (and tests/examples.sh): examples/gscheme on
# tests/gscheme/*.scm against .out (stdout and stderr; "[exit N]" last when
# it isn't 0). NAME.repl.scm is fed to stdin (the REPL, which goes on
# after an error); others are run as files. Each .out is checked against
# Chez Scheme too, where chez-scheme is installed, unless the file's first
# line starts "; gscheme only" (how procedures print, errors, heap-size).
# Honours GXC and CC.
set -eu
. tests/lib.sh
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
export GXC=${GXC:-./gxc}
sh tools/gx -o "$tmp/gscheme" examples/gscheme/gscheme.gx
fail=0
n=0
for f in tests/gscheme/*.scm; do
	n=$((n + 1))
	out=${f%.scm}.out
	case $f in
	*.repl.scm) st=0; lim "$tmp/gscheme" < "$f" > "$tmp/got" 2>&1 || st=$? ;;
	*) st=0; lim "$tmp/gscheme" "$f" > "$tmp/got" 2>&1 || st=$? ;;
	esac
	[ "$st" -eq 0 ] || echo "[exit $st]" >> "$tmp/got"
	if ! diff -u "$out" "$tmp/got" > "$tmp/diff"; then
		echo "FAIL: gscheme $f" >&2
		head -20 "$tmp/diff" >&2
		fail=$((fail + 1))
	fi
	if command -v chez-scheme > /dev/null && ! head -n 1 "$f" | grep -q '^; gscheme only'; then
		lim chez-scheme --script "$f" > "$tmp/chez" 2>&1 || true
		if ! diff -u "$out" "$tmp/chez" > "$tmp/diff"; then
			echo "FAIL: Chez Scheme disagrees with $out" >&2
			head -20 "$tmp/diff" >&2
			fail=$((fail + 1))
		fi
	fi
done
if ! command -v chez-scheme > /dev/null; then
	sh tests/skip.sh chez "gscheme: no chez-scheme: expected outputs not checked against it" || exit 1
fi
[ "$fail" -eq 0 ] || { echo "gscheme: $fail of $n failed" >&2; exit 1; }
echo "gscheme: $n programs ok"
