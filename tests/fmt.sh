#!/bin/sh
# gxc -f on every .gx file in the tree: the result must parse to the same
# AST (formatting never changes a program) and be a fixed point (formatting
# twice changes nothing). Files that don't parse are skipped (the _fail tests),
# and must not crash the formatter if they lex. tests/fmt/*.gx: input whose
# formatted form is the golden .out.
set -eu
bin=${GXC:-./gxc}
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
n=0
bad=0
# the AST of $1 into $2, fails if $1 doesn't parse; a fn literal's name is
# where it starts, which reindenting moves, so it is left out
ast() {
	"$bin" -p "$1" > "$2.raw" || return 1
	sed 's/fn literal ([0-9]*:[0-9]*)/fn literal/g' "$2.raw" > "$2"
}
# not dotfiles: other checks' temporary copies (tests/fmtfuzz.sh) may come and go;
# not what fuzzers keep (nightly/*/failures, fuzz-failures): untracked, and
# unformatted, so the result would depend on what earlier runs left behind
for f in $(find . \( -path ./nightly -o -path ./fuzz-failures \) -prune -o \
	-name '*.gx' -not -name '.*' -not -path './tests/fmt/*' -print | sort); do
	dir=$(dirname "$f")
	g="$dir/.fmt_check_$$.gx" # next to f, so imports resolve the same way
	if ! "$bin" -f "$f" > "$g" 2> "$tmp/err"; then
		rm -f "$g"
		continue # doesn't lex: a lexer _fail test
	fi
	if ast "$f" "$tmp/a" 2>/dev/null; then
		if ! ast "$g" "$tmp/b" 2> "$tmp/err" || ! cmp -s "$tmp/a" "$tmp/b"; then
			echo "FAIL (formatting changed the program): $f"
			diff -u "$f" "$g" | head -20
			bad=$((bad + 1))
		fi
	fi
	"$bin" -f "$g" > "$tmp/twice"
	if ! cmp -s "$g" "$tmp/twice"; then
		echo "FAIL (not a fixed point): $f"
		diff -u "$g" "$tmp/twice" | head -20
		bad=$((bad + 1))
	fi
	rm -f "$g"
	n=$((n + 1))
done
for f in tests/fmt/*.gx; do
	[ -e "$f" ] || continue
	"$bin" -f "$f" | diff -u "${f%.gx}.out" - || bad=$((bad + 1))
	n=$((n + 1))
done
echo "fmt: $n files, $bad failures"
[ "$bad" -eq 0 ]
