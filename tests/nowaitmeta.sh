#!/bin/sh
# make check-nowaitmeta (in make check): gxc -w against nowait. For every
# tests/run program that prints what its .out says (no .in, .args, panics),
# each function gxc -w says never waits is marked nowait; gxc must accept
# them all (what it infers, it can promise), and the program, built with the
# backstop (-DGXR_CHECK_NOWAIT), must print the same.
# Honours GXC.
set -eu
. tests/lib.sh
bin=${GXC:-./gxc}
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
progs=0 marked=0 fail=0
for src in tests/run/*.gx; do
	base=${src%.gx}
	[ -f "$base.out" ] || continue
	[ -f "$base.in" ] || [ -f "$base.args" ] || [ -f "$base.sched" ] && continue
	case $src in *_panic.gx) continue ;; esac
	grep -q '^// e2e: a network namespace of its own' "$src" && continue
	lines=$("$bin" -w "$src" 2> /dev/null | sed -n 's/^[^:]*:\([0-9]*\): .*: never waits$/\1/p') || continue
	[ -n "$lines" ] || continue
	name=$(basename "$base")
	mkdir "$tmp/$name"
	cp tests/run/*.gx "$tmp/$name/" 2> /dev/null # modules it imports, beside it
	mkdir "$tmp/$name/lib" # not cp -R: fmtfuzz.sh, run beside this, has dot files there for a moment
	cp tests/run/lib/*.gx "$tmp/$name/lib/"
	n=0
	for l in $lines; do
		sed -i "${l}s/^\(pub \)\{0,1\}fn /\1nowait fn /" "$tmp/$name/$name.gx"
		n=$((n + 1))
	done
	progs=$((progs + 1)) marked=$((marked + n))
	if ! GX_ROOT=$(pwd) "$bin" "$tmp/$name/$name.gx" > "$tmp/$name/p.c" 2> "$tmp/$name/err"; then
		echo "FAIL: nowaitmeta: $src: gxc -w says never waits, nowait refused:" >&2
		grep 'error' "$tmp/$name/err" | head -3 >&2
		fail=$((fail + 1))
		continue
	fi
	libs=$(sed -n '1s|^/\* gx-link:\(.*\) \*/$|\1|p' "$tmp/$name/p.c")
	# shellcheck disable=SC2086
	cc -std=c11 -w -DGXR_CHECK_NOWAIT -o "$tmp/$name/p" "$tmp/$name/p.c" $libs -lm || {
		echo "FAIL: nowaitmeta: $src doesn't build" >&2
		fail=$((fail + 1))
		continue
	}
	if ! lim "$tmp/$name/p" < /dev/null > "$tmp/$name/out" 2> /dev/null || ! cmp -s "$tmp/$name/out" "$base.out"; then
		echo "FAIL: nowaitmeta: $src prints otherwise with its functions nowait" >&2
		diff "$base.out" "$tmp/$name/out" | head -5 >&2 || true
		fail=$((fail + 1))
	fi
done
[ "$fail" = 0 ] || { echo "nowaitmeta: $fail failed" >&2; exit 1; }
echo "nowaitmeta: $progs programs, $marked functions made nowait, all accepted, the same output"
