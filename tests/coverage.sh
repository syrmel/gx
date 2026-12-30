#!/bin/sh
# make coverage (in make check): gxc built with --coverage (-O0, into cov/)
# runs the goldens, e2e, the examples, the fuzz smoke and the mutation
# tests; gcov's line and branch coverage of the checker and the escape
# analysis must not fall below tests/coverage.floor (raise the floor when
# tests add coverage; it never goes down). Every line no test runs is listed
# in cov/uncovered.txt (file:line: source), the list to read for missing
# tests. Needs gcc and its gcov; SRC (from the Makefile) names the sources.
set -eu
: "${SRC:?SRC: the compiler's sources (make coverage sets it)}"
cc=${CC:-cc}
floor=tests/coverage.floor
fail() { echo "FAIL: coverage: $*" >&2; exit 1; }
if ! command -v gcov > /dev/null || ! "$cc" --version 2> /dev/null | grep -q -i 'gcc\|free software'; then
	exec sh tests/skip.sh gcc "coverage needs gcc and gcov"
fi
rm -rf cov
mkdir cov
for f in $SRC; do
	o=cov/$(basename "${f%.c}").o
	"$cc" -std=c11 -O0 -g --coverage -c "$f" -o "$o" || fail "building $f"
done
"$cc" --coverage -o cov/gxc cov/*.o || fail "linking"

# what runs: each must pass, as in make check (GX_ROOT=.: G's library here,
# and the messages that name it read as they do with ./gxc)
export GXC=cov/gxc GX_ROOT=.
# gx's cache is shared, and gx rebuilds its own tools only when gxc is newer:
# with it, whether cov/gxc compiled them hung on what else had run (2026-11-28:
# esc_grow.c under its floor in a parallel make check)
export GX_CACHE="$(pwd)/cov/cache"
unset GX_BIND_BIN GX_LSP_BIN
sh tests/run.sh > cov/log 2>&1 || fail "tests/run.sh (cov/log)"
for f in tools/*.gx; do # gx's tools: nothing else is sure to compile them all
	"$GXC" "$f" > /dev/null 2>> cov/log || fail "$f (cov/log)"
done
sh tests/e2e.sh >> cov/log 2>&1 || fail "tests/e2e.sh (cov/log)"
sh tests/examples.sh >> cov/log 2>&1 || fail "tests/examples.sh (cov/log)"
sh tests/wait.sh >> cov/log 2>&1 || fail "tests/wait.sh (cov/log)"
sh tests/stores.sh >> cov/log 2>&1 || fail "tests/stores.sh (cov/log)"
if command -v clang > /dev/null && command -v python3 > /dev/null; then
	N=50 sh tests/fuzz.sh >> cov/log 2>&1 || fail "tests/fuzz.sh (cov/log)"
fi
sh tests/mutate.sh all >> cov/log 2>&1 || fail "tests/mutate.sh (cov/log)"
if command -v python3 > /dev/null; then # the marks: constfuzz's read-only oracle, each switch off in turn
	python3 -I tests/constfuzz.py -n 10 --mutant each >> cov/log 2>&1 || fail "constfuzz (cov/log)"
fi

: > cov/uncovered.txt
status=0
while read -r file lfloor bfloor; do
	case $file in '#'* | '') continue ;; esac
	got=$(gcov -b -n -o cov "$file" 2> /dev/null | awk -v f="$file" '
		$0 == "File '\''" f "'\''" { on = 1; next }
		/^File / { on = 0 }
		on && /^Lines executed:/ { sub(/.*:/, ""); sub(/%.*/, ""); l = $0 }
		on && /^Taken at least once:/ { sub(/.*:/, ""); sub(/%.*/, ""); b = $0 }
		END { if (l != "" && b != "") print l, b }')
	[ -n "$got" ] || fail "no gcov data for $file"
	set -- $got
	echo "coverage: $file lines $1% (floor $lfloor), branches taken $2% (floor $bfloor)"
	if awk -v l="$1" -v b="$2" -v lf="$lfloor" -v bf="$bfloor" 'BEGIN { exit !(l < lf || b < bf) }'; then
		echo "FAIL: coverage: $file fell below its floor (tests/coverage.floor)" >&2
		status=1
	elif awk -v l="$1" -v b="$2" -v lf="$lfloor" -v bf="$bfloor" 'BEGIN { exit !(l >= lf + 1 || b >= bf + 1) }'; then
		echo "coverage: $file is a point or more above its floor: raise it in $floor"
	fi
	# the lines no test runs, for reading
	gcov -o cov "$file" > /dev/null 2>&1 || true # writes NAME.gcov here
	g=cov/$(basename "$file").gcov
	mv "$(basename "$file").gcov" "$g" 2> /dev/null || true
	[ -e "$g" ] && awk -v f="$file" -F: '$1 ~ /#####/ { s = $0; sub(/^[^:]*:[^:]*:/, "", s); n = $2; sub(/^ +/, "", n); print f ":" n ": " s }' "$g" >> cov/uncovered.txt
done < "$floor"
echo "coverage: $(wc -l < cov/uncovered.txt) lines no test runs: cov/uncovered.txt"
exit $status
