#!/bin/sh
# gx test: tests/gtest/*.gx against tests/gtest/out (passes, failures of
# each kind, a file that doesn't build, -v, -r, -t), and the exit status; the
# main program of a file with tests still builds and runs. Honours GXC, CC.
set -eu
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
export GX_CACHE="$tmp/cache"
{
	sh tools/gx test tests/gtest && echo "exit 0" || echo "exit $?"
	sh tools/gx test -v -r passes tests/gtest/sample.gx && echo "exit 0" || echo "exit $?"
	sh tools/gx run tests/gtest/sample.gx
} > "$tmp/out" 2>&1
diff -u tests/gtest/out "$tmp/out"
# -t: a test past its limit fails (and is named so), the others run (a
# directory of its own: tests/gtest above would wait out the default)
st=0
sh tools/gx test -t 1 tests/gtest-slow > "$tmp/slow" 2>&1 || st=$?
[ $st = 1 ] || { echo "FAIL: gtest -t: status $st" >&2; cat "$tmp/slow" >&2; exit 1; }
grep -q 'FAIL  tests/gtest-slow/hang.gx: hangs (time limit: 1 s)' "$tmp/slow" &&
	grep -q 'gx test: 2 passed, 1 failed' "$tmp/slow" || { echo "FAIL: gtest -t" >&2; cat "$tmp/slow" >&2; exit 1; }
# -san: a test overrunning its buffer passes plainly, fails under the sanitizers
sh tools/gx test tests/gtest-san > "$tmp/plain" 2>&1 || { echo "FAIL: gtest-san without -san" >&2; cat "$tmp/plain" >&2; exit 1; }
st=0
# no -static from the environment (check-musl's static pass): ASan has no static runtime
CC= CFLAGS= LDLIBS= sh tools/gx test -san tests/gtest-san > "$tmp/san" 2>&1 || st=$?
if grep -q 'gx: -san: no compiler here builds' "$tmp/san"; then
	echo "gtest: -san not checked (no compiler here builds with the sanitizers)"
else
	[ $st = 1 ] && grep -q 'FAIL  tests/gtest-san/overrun.gx: overruns' "$tmp/san" &&
		grep -q 'gx test: 1 passed, 1 failed' "$tmp/san" || { echo "FAIL: gtest -san" >&2; cat "$tmp/san" >&2; exit 1; }
fi
echo "gtest: ok"
