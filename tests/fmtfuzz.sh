#!/bin/sh
# usage: tests/fmtfuzz.sh [ROUNDS]   (make fmtfuzz)
# The formatter on untidy input: every .gx file that parses (except those with
# raw strings, whose lines are content) is messed up ROUNDS times (default 3):
# each line re-indented at random (spaces, tabs, none), trailing blanks added,
# blank lines doubled. gxc -f of that must be exactly gxc -f of the original
# (so it parses to the same AST), and a fixed point. A C block's lines are left alone (C is kept as written).
# Files run $JOBS at a time (default: one per CPU); round r of the i-th file
# in the sorted list uses awk seed "r i". (fmtfuzz.sh --one I FILE is a
# worker: it reports into $FMTFUZZ_TMP.)
set -eu
bin=${GXC:-./gxc}
rounds=${ROUNDS:-${1:-3}}
. tests/lib.sh

# the AST of $1 into $2, fails if $1 doesn't parse; a fn literal's name is
# where it starts, which reindenting moves, so it is left out (as in tests/fmt.sh)
ast() {
	"$bin" -p "$1" > "$2.raw" || return 1
	sed 's/fn literal ([0-9]*:[0-9]*)/fn literal/g' "$2.raw" > "$2"
}

one() { # i file: prints "runs failures" last
	i=$1 f=$2 t=$tmp/w$1
	n=0 bad=0
	mkdir "$t"
	if grep -q '`' "$f" || ! ast "$f" "$t/a" 2> /dev/null ||
		! "$bin" -f "$f" > "$t/want" 2> /dev/null; then
		rm -rf "$t"
		echo "0 0"
		return
	fi
	dir=$(dirname "$f")
	r=1
	while [ "$r" -le "$rounds" ]; do
		g="$dir/.fmtfuzz_$$.gx" # next to f, so imports resolve the same way
		awk -v seed="$r$i" '
			BEGIN { srand(seed) }
			c { print; if ($0 == cind "}") c = 0; next } # inside a C block: as written
			/^[ \t]*C[ \t]*\{[ \t]*$/ { c = 1; cind = $0; sub(/C.*/, "", cind); print; next }
			{
				line = $0
				sub(/^[ \t]+/, "", line)
				k = int(rand() * 4)
				ind = k == 0 ? "" : k == 1 ? "  " : k == 2 ? "\t\t\t" : " \t "
				if (line == "") { print ""; if (rand() < 0.5) print ""; next }
				print ind line (rand() < 0.3 ? "  \t" : "")
			}' "$f" > "$g"
		cp "$g" "$t/in"
		ok=1
		if ! "$bin" -f "$g" > "$t/f1" 2> "$t/err"; then
			ok=0
		else
			cmp -s "$t/f1" "$t/want" || ok=0
			cp "$t/f1" "$g"
			ast "$g" "$t/b" 2> /dev/null || ok=0
			[ $ok = 1 ] && ! cmp -s "$t/a" "$t/b" && ok=0
			[ $ok = 1 ] && "$bin" -f "$g" > "$t/f2" 2> /dev/null && ! cmp -s "$t/f1" "$t/f2" && ok=0
		fi
		if [ $ok = 0 ]; then
			mkdir -p fuzz-failures
			echo "FAIL: $f (round $r)"
			cp "$t/in" "fuzz-failures/fmt-$(basename "$f" .gx)-$r.gx"
			bad=$((bad + 1))
		fi
		rm -f "$g"
		n=$((n + 1))
		r=$((r + 1))
	done
	rm -rf "$t"
	echo "$n $bad"
}

if [ "${1:-}" = --one ]; then
	tmp=$FMTFUZZ_TMP
	one "$2" "$3" > "$tmp/$2.log" 2>&1
	exit 0
fi
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
export FMTFUZZ_TMP="$tmp" ROUNDS="$rounds"
# not dotfiles: other checks' temporary copies (tests/fmt.sh) may come and go;
# not what fuzzers keep (nightly/*/failures, fuzz-failures): see tests/fmt.sh
find . \( -path ./nightly -o -path ./fuzz-failures \) -prune -o \
	-name '*.gx' -not -name '.*' -not -path './tests/fmt/*' -print | sort | awk '{ print NR, $0 }' > "$tmp/files"
xargs -P "$(njobs)" -n 2 sh "$0" --one < "$tmp/files" || true # a worker that died: below
n=0
bad=0
while read -r i f; do
	if [ -s "$tmp/$i.log" ]; then
		sed '$d' "$tmp/$i.log"
		read -r rn rb <<EOF
$(tail -n 1 "$tmp/$i.log")
EOF
		case "$rn $rb" in
		*[!0-9\ ]* | " "*) echo "FAIL: $f (the worker died)"; rn=0 rb=1 ;;
		esac
		n=$((n + rn)) bad=$((bad + rb))
	else
		echo "FAIL: $f (the worker died)"
		bad=$((bad + 1))
	fi
done < "$tmp/files"
echo "fmtfuzz: $n runs, $bad failed"
[ "$bad" = 0 ]
