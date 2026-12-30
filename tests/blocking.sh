#!/bin/sh
# blocks beyond tests/run/blocking.gx: one pool thread (GX_BLOCKING_THREADS=1)
# still serves four calls that wait for one another's writer; the pool size is
# taken from the environment and clamped; with tcc (no threads) the calls run
# in place and a program that doesn't need them to overlap works. Honours GXC.
set -eu
export GXC=${GXC:-./gxc}
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
fail() { echo "FAIL: blocking: $*" >&2; exit 1; }

sh tools/gx -o "$tmp/blocking" tests/run/blocking.gx
for n in 1 2 4 99999 -3 x; do
	GX_BLOCKING_THREADS=$n "$tmp/blocking" > "$tmp/out" || fail "GX_BLOCKING_THREADS=$n: status $?"
	cmp -s "$tmp/out" tests/run/blocking.out || fail "GX_BLOCKING_THREADS=$n: output differs"
done

if command -v tcc > /dev/null; then
	cat > "$tmp/inplace.gx" <<'GX'
C {
	#include <unistd.h>
	static int twice(int v)
	{
		usleep(1000);
		return v * 2;
	}
}

blocks fn C.twice(v i32) i32

fn work(i int) {
	println("${i}: ${C.twice(i32(i))}")
}

fn main() {
	taskgroup {
		spawn work(1)
	}
	println("main: ${C.twice(21)}")
}
GX
	$GXC "$tmp/inplace.gx" > "$tmp/inplace.c"
	tcc -Wall -Werror -o "$tmp/inplace" "$tmp/inplace.c" || fail "tcc rejected the generated C"
	[ "$("$tmp/inplace")" = "1: 2
main: 42" ] || fail "tcc: the calls run in place and give their results"
else
	sh tests/skip.sh tcc "blocking under tcc needs tcc" || exit 1
fi
echo "blocking: ok"
