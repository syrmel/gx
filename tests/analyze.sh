#!/bin/sh
# tests/analyze.sh: clang's static analyzer over the C gxc writes for every
# program of the tree (the runtime, the library's C blocks and the
# program's own C included), as the C side's check of the boundary.
# (deadcode is off: a G program's unused stores are G's own business;
# temporaries' numbers are left out of the keys: gxt_N.)
# Findings are reduced to stable keys:
#   FILE.gx:LINE: message [checker]           in G source (#line maps it)
#   runtime FUNCTION: message [checker]       in the C gxc writes itself
# and must be exactly the reviewed ones in tests/analyze/expected (each
# with its reason there); a new one, or one gone, fails. One marked "? "
# may or may not appear: the analyzer reports it on some runs only.
# -u writes the keys found to tests/analyze/expected.new to review.
# Built with -DGXR_NO_POOL_DEBUG: GX_POOL_DEBUG's quarantine (freed pools kept
# on purpose) is not analyzed; -P runs, ASan and tests/mutate.sh cover it.
# C that doesn't compile is a finding too ("analyzer failed").
# PROGS= analyzes those programs instead; GXC= another gxc.
# JOBS= parallel jobs (default: one per CPU). Needs clang.
# ANALYZER=gcc runs gcc's -fanalyzer instead, against tests/analyze/expected-gcc
# (make check-analyze-gcc); needs gcc 10 or later.
set -eu
ana=${ANALYZER:-clang}
expected=tests/analyze/expected
[ "$ana" = gcc ] && expected=tests/analyze/expected-gcc
command -v "$ana" > /dev/null || exec sh tests/skip.sh "$ana" "analyze needs $ana"
tmp=$(mktemp -d) && [ -d "$tmp" ] || { echo "analyze: mktemp failed" >&2; exit 1; }
trap 'rm -rf "$tmp"' EXIT
jobs=${JOBS:-$(nproc 2> /dev/null || echo 4)}
export GX_ROOT=${GX_ROOT:-$(pwd)} GXC=${GXC:-./gxc} tmp ana

# one program: its findings as KEY<TAB>PROGRAM lines
one() {
	f=$1
	c=$tmp/$(echo "$f" | tr / _).c
	"$GXC" -o "$c" "$f" 2> /dev/null || { printf 'gxc failed\t%s\n' "$f"; return 0; }
	st=0
	if [ "$ana" = gcc ]; then
		gcc -fanalyzer -DGXR_NO_POOL_DEBUG -std=c11 -O0 -c -o /dev/null "$c" > "$c.log" 2>&1 || st=$?
	else
		clang --analyze -DGXR_NO_POOL_DEBUG -Xclang -analyzer-disable-checker -Xclang deadcode -std=c11 -o /dev/null "$c" > "$c.log" 2>&1 || st=$?
	fi
	# C it can't compile, or the analyzer dying, has no findings: a key of its own
	[ "$st" = 0 ] || printf 'analyzer failed: %s\t%s\n' "$f" "$f"
	grep ': warning: ' "$c.log" | sed -e "s|^$GX_ROOT/||" -e 's/gxt_[0-9]*/gxt_N/g' | while IFS= read -r w; do
		loc=${w%%: warning: *}
		msg=${w#*: warning: }
		file=${loc%%:*}
		rest=${loc#*:}
		line=${rest%%:*}
		if [ "$file" = "$c" ]; then # in the C gxc writes: the function it is in
			fn=$(awk -v n="$line" 'NR <= n && /^[A-Za-z].*\(/ && !/;[ \t]*$/ { s = $0 }
				NR == n { sub(/\(.*/, "", s); sub(/.*[ *]/, "", s); print s; exit }' "$c")
			printf 'runtime %s: %s\t%s\n' "$fn" "$msg" "$f"
		else
			printf '%s:%s: %s\t%s\n' "$file" "$line" "$msg" "$f"
		fi
	done
}

if [ -n "${PROGS+set}" ]; then
	progs=$PROGS
else
	progs=$(grep -l '^fn main(' lib/*.gx tests/run/*.gx tests/prov/*.gx examples/*.gx examples/*/*.gx coreutils/*.gx tests/book/*.gx \
		tools/*.gx 2> /dev/null) || true
fi
[ -n "$progs" ] || { echo "FAIL: analyze: no program to analyze" >&2; exit 1; }
# POSIX sh can't export functions: each job runs this script's one() through sh -c
for f in $progs; do echo "$f"; done |
	xargs -P "$jobs" -I{} sh -c "$(sed -n '/^one() {/,/^}/p' "$0")"'; one "$1"' sh {} > "$tmp/found"
cut -f1 "$tmp/found" | sort -u > "$tmp/keys"
n=$(echo "$progs" | wc -w)
echo "analyze: $n programs, $(wc -l < "$tmp/keys") distinct findings"
if [ "${1:-}" = -u ]; then
	cp "$tmp/keys" "$expected.new"
	echo "analyze: wrote $expected.new"
	exit 0
fi
# a reviewed finding the analyzer reports on some runs only ("? KEY"): neither its presence nor its absence counts
grep -v '^#' "$expected" | grep . | grep -v '^? ' | sort -u > "$tmp/want" || true
sed -n 's/^? //p' "$expected" > "$tmp/maybe"
grep -v -x -F -f "$tmp/maybe" "$tmp/keys" > "$tmp/keys2" || true
mv "$tmp/keys2" "$tmp/keys"
if ! diff -u "$tmp/want" "$tmp/keys"; then
	echo "analyze: FAIL: the findings differ from $expected (- expected, + now); e.g. where:"
	diff "$tmp/want" "$tmp/keys" | sed -n 's/^> //p' | head -5 | while IFS= read -r k; do
		grep -F "$k" "$tmp/found" | head -1 | cut -f2 | sed "s|^|  $k  <- |"
	done
	exit 1
fi
echo "analyze: ok"
