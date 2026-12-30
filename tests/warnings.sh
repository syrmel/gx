#!/bin/sh
# tests/warnings.sh (make check-warnings): the C gxc writes for every
# program of the tree, compiled with gcc's and clang's extra warnings
# (beyond the -Wall -Wextra -pedantic -Werror every build already has):
# conversions, shadowing, alignment, qualifiers, null dereferences, and so
# on, at -O2 where some warnings need the optimizer.
# Left out as noise: -Wcast-qual (G's read-only is gxc's to check, and the C
# drops const where a view is made), clang's -Wunreachable-code (cleanup
# after a return or panic), -Wunused-macros (the runtime's switches), -Wundef (it
# relies on undefined switches being 0), -Wfloat-equal (G's == on floats is
# C's), -Wswitch-enum, -Wpadded.
# Findings are reduced to stable keys, as tests/analyze.sh does:
#   gcc|clang FILE.gx:LINE: message [flag]       in G source (#line maps it)
#   gcc|clang runtime FUNCTION: message [flag]   in the C gxc writes itself
# and must be exactly the reviewed ones in tests/warnings/expected (each
# with its reason there); a new one, or one gone, fails.
# -u writes the keys found to tests/warnings/expected.new to review.
# JOBS= parallel jobs (default: one per CPU). Needs gcc (cc); clang is used if there.
set -eu
tmp=$(mktemp -d) && [ -d "$tmp" ] || { echo "warnings: mktemp failed" >&2; exit 1; }
trap 'rm -rf "$tmp"' EXIT
jobs=${JOBS:-$(nproc 2> /dev/null || echo 4)}
gccflags="-Wconversion -Wshadow -Wcast-align -Wstrict-aliasing=2 -Wnull-dereference -Wformat=2
 -Wduplicated-cond -Wduplicated-branches -Wlogical-op -Wdouble-promotion -Wstrict-prototypes -Wredundant-decls
 -Wvla -Warray-bounds=2 -Wstringop-overflow=4 -Wwrite-strings"
clangflags="-Wconversion -Wshadow -Wcast-align -Wformat=2 -Wimplicit-fallthrough -Wstrict-prototypes
 -Wcomma -Wshift-sign-overflow -Wextra-semi-stmt -Wassign-enum -Wconditional-uninitialized
 -Wnull-pointer-arithmetic -Wpointer-arith -Wdouble-promotion"
export GX_ROOT=${GX_ROOT:-$(pwd)} tmp gccflags clangflags
have_clang=0
command -v clang > /dev/null && have_clang=1
export have_clang

# one program: its findings as KEY<TAB>PROGRAM lines
one() {
	f=$1
	c=$tmp/$(echo "$f" | tr / _).c
	./gxc -o "$c" "$f" 2> /dev/null || { printf 'gxc failed\t%s\n' "$f"; return 0; }
	{
		# shellcheck disable=SC2086
		cc -std=c11 -O2 -c -o /dev/null $gccflags "$c" 2>&1 | sed 's/^/gcc /' || true
		# shellcheck disable=SC2086
		if [ "$have_clang" = 1 ]; then clang -std=c11 -O2 -c -o /dev/null $clangflags "$c" 2>&1 | sed 's/^/clang /' || true; fi
	} | grep ': warning: ' | sed -e "s#^\(gcc\|clang\) $GX_ROOT/#\1 #" -e 's/gxt_[0-9]*/gxt_N/g' | while IFS= read -r w; do
		cc_=${w%% *}
		w=${w#* }
		loc=${w%%: warning: *}
		msg=${w#*: warning: }
		file=${loc%%:*}
		rest=${loc#*:}
		line=${rest%%:*}
		if [ "$file" = "$c" ]; then # in the C gxc writes: the function it is in
			fn=$(awk -v n="$line" 'NR <= n && /^[A-Za-z].*\(/ && !/;[ \t]*$/ { s = $0 }
				NR == n { sub(/\(.*/, "", s); sub(/.*[ *]/, "", s); print s; exit }' "$c")
			printf '%s runtime %s: %s\t%s\n' "$cc_" "$fn" "$msg" "$f"
		else
			printf '%s %s:%s: %s\t%s\n' "$cc_" "$file" "$line" "$msg" "$f"
		fi
	done
}

progs=$(grep -l '^fn main(' lib/*.gx tests/run/*.gx tests/prov/*.gx examples/*.gx examples/*/*.gx coreutils/*.gx tests/book/*.gx \
	tools/*.gx 2> /dev/null)
# POSIX sh can't export functions: each job runs this script's one() through sh -c
for f in $progs; do echo "$f"; done |
	xargs -P "$jobs" -I{} sh -c "$(sed -n '/^one() {/,/^}/p' "$0")"'; one "$1"' sh {} > "$tmp/found"
cut -f1 "$tmp/found" | sort -u > "$tmp/keys"
n=$(echo "$progs" | wc -w)
echo "warnings: $n programs, $(wc -l < "$tmp/keys") distinct findings"
if [ "${1:-}" = -u ]; then
	cp "$tmp/keys" tests/warnings/expected.new
	echo "warnings: wrote tests/warnings/expected.new"
	exit 0
fi
grep -v '^#' tests/warnings/expected | grep . | sort -u > "$tmp/want" || true
if ! diff -u "$tmp/want" "$tmp/keys"; then
	echo "warnings: FAIL: the findings differ from tests/warnings/expected (- expected, + now); e.g. where:"
	diff "$tmp/want" "$tmp/keys" | sed -n 's/^> //p' | head -5 | while IFS= read -r k; do
		grep -F "$k" "$tmp/found" | head -1 | cut -f2 | sed "s|^|  $k  <- |"
	done
	exit 1
fi
echo "warnings: ok"
