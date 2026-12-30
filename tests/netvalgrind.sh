#!/bin/sh
# make check-net-valgrind [TESTS="udp unixgram unixstream net ..."]: the tests of lib/net's
# datagrams (tests/run/NAME.gx) run again under valgrind, which fails on any
# read of memory the program never wrote. The ordinary run can't: an
# uninitialised sockaddr_storage (an unbound Unix sender) read as if it held
# a family passed every golden for a day. Needs valgrind (skipped, cause
# valgrind, without it) and a C compiler.
# --max-stackframe=32768: a task runs on an mmap'd stack of its own, the stacks
# lie side by side, and valgrind takes a switch between two of them for a
# stack shrink (the default limit is 2 MB), marking the other task's control
# block (at the top of its stack) unreadable: hundreds of invalid reads in the
# scheduler. Below the 64 KB guard, every switch counts as a switch. A C frame
# over 32 KB is then untracked, nothing else is.
set -eu
tests=${TESTS:-udp unixgram unixstream net udpbuf netlinemax netport}
fail() { echo "FAIL: net-valgrind: $*" >&2; exit 1; }
# the tests are looked for first: a wrong name fails on a machine without valgrind too
n=0
for t in $tests; do
	[ -f "tests/run/$t.gx" ] && [ -f "tests/run/$t.out" ] || fail "no such test: tests/run/$t.gx and .out"
	n=$((n + 1))
done
[ "$n" -ge 1 ] || fail "no test to run"
command -v valgrind > /dev/null || exec sh tests/skip.sh valgrind "check-net-valgrind needs valgrind"
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
for t in $tests; do
	cp "tests/run/$t.gx" "tests/run/$t.out" "$tmp/"
done
E2E_DIR=$tmp E2E_PRE="valgrind -q --max-stackframe=32768 --error-exitcode=9" sh tests/e2e.sh > "$tmp/log" 2>&1 || { cat "$tmp/log" >&2; fail "a test failed under valgrind (above)"; }
grep -q "pass=$n fail=0" "$tmp/log" || { cat "$tmp/log" >&2; fail "expected $n tests to pass"; }
echo "net-valgrind: $n tests clean under valgrind"
