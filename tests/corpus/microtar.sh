#!/bin/sh
# microtar.gx against rxi/microtar's microtar.c: scripts of archive operations
# on archives written, generated and damaged (ref/targen.py) through the
# original built from the fetched source (ref/microtar_dump.c) and through the
# port (microtar/dump.gx): every result, state, header and byte of data equal,
# and every file left behind. The original is built with AddressSanitizer,
# UBSan, _FORTIFY_SOURCE=2 and -ftrivial-auto-var-init=zero (a variable it may
# leave unset reads as zero, as the port starts it). A case it is stopped on is
# not compared past that: the port must print what the original did up to
# there, then fail that operation, and must not panic. One it doesn't finish in
# 10 s is left out and counted. Fetched by tests/corpus/fetch.sh into
# $CORPUS_DIR (default $TMPDIR/corpus-src); without it, python3 or a compiler
# with the sanitizers this says SKIPPED. Honours GXC and CC; N (cases, 900)
# and SEED.
set -eu
tmp=$(mktemp -d) && [ -d "$tmp" ] || { echo "FAIL: corpus microtar: mktemp failed" >&2; exit 1; }
trap 'rm -rf "$tmp"' EXIT
export GXC=${GXC:-./gxc} GX_CACHE="$tmp/cache" GX_MAX_MEMORY=${GX_MAX_MEMORY:-256M}
export ASAN_OPTIONS=detect_leaks=0:exitcode=99
fail() { echo "FAIL: corpus microtar: $*" >&2; exit 1; }
skip() { cause=$1; shift; exec sh tests/skip.sh "$cause" "corpus microtar: $*"; }
command -v python3 > /dev/null || skip python3 "no python3"
src=${CORPUS_DIR:-${TMPDIR:-/tmp}/corpus-src}
sh tests/corpus/fetch.sh "$src" > "$tmp/fetch.out" 2>&1 || {
	rc=$?
	cat "$tmp/fetch.out" >&2
	[ "$rc" = 3 ] || exit 1 # a changed pinned file is a failure; only no network is a skip
	skip network "the originals are not available (tests/corpus/fetch.sh needs the network once)"
}
orig=$src/microtar/src
printf 'int main(void) { return 0; }\n' > "$tmp/probe.c"
san="-g -O1 -fsanitize=address,undefined -fno-sanitize-recover=all -ftrivial-auto-var-init=zero -fsigned-char"
cc=
for c in ${CC:-cc clang}; do
	if $c $san -o "$tmp/probe" "$tmp/probe.c" > /dev/null 2>&1 && "$tmp/probe"; then
		cc=$c
		break
	fi
done
[ -n "$cc" ] || skip asan "no compiler with the sanitizers (tried ${CC:-cc, clang})"
# ref: what is compared; ref_san: the sanitizers alone, to count what each stops
$cc $san -D_FORTIFY_SOURCE=2 -w -I"$orig" -o "$tmp/ref" tests/corpus/ref/microtar_dump.c "$orig/microtar.c" || fail "oracle build"
$cc $san -U_FORTIFY_SOURCE -w -I"$orig" -o "$tmp/ref_san" tests/corpus/ref/microtar_dump.c "$orig/microtar.c" || fail "oracle build"
sh tools/gx -o "$tmp/mt_g" tests/corpus/microtar/dump.gx || fail "build"
. tests/corpus/rustlib.sh
ports=$tmp/mt_g
[ -z "$rustbin" ] || [ ! -x "$rustbin/microtar_dump" ] || ports="$ports $rustbin/microtar_dump"
mkdir "$tmp/t"
python3 -I tests/corpus/ref/targen.py "${SEED:-1}" "${N:-900}" "$tmp/t"
run() { # PROGRAM CASE DIR OUT: in a copy of the case, status in $st
	mkdir "$3"
	cp "$2"/* "$3"
	st=0
	# the braces keep the shell's own "Aborted" off our output
	(
		cd "$3" || exit 125
		timeout 10 "$1" script > "$4" 2> "$4.err"
		exit $?
	) 2> /dev/null || st=$?
}
n=0 stopped=0 bysan=0 slow=0
for c in "$tmp"/t/*; do
	case_id="$(basename "$c") (SEED=${SEED:-1})"
	run "$tmp/ref" "$c" "$tmp/c" "$tmp/c.out"
	cst=$st
	if [ "$cst" = 124 ]; then
		slow=$((slow + 1))
		rm -r "$tmp/c"
		continue
	fi
	if [ "$cst" != 0 ]; then
		grep -q -e 'AddressSanitizer' -e 'runtime error' -e 'buffer overflow detected' "$tmp/c.out.err" ||
			fail "case $case_id: the original: status $cst: $(head -n 3 "$tmp/c.out.err")"
		stopped=$((stopped + 1))
		run "$tmp/ref_san" "$c" "$tmp/s" "$tmp/s.out"
		[ "$st" = 0 ] || [ "$st" = 124 ] || bysan=$((bysan + 1))
		rm -r "$tmp/s"
	fi
	for p in $ports; do
		run "$p" "$c" "$tmp/p" "$tmp/p.out"
		[ "$st" = 0 ] || fail "$(basename "$p") on case $case_id: status $st: $(tail -n 3 "$tmp/p.out.err")"
		if [ "$cst" = 0 ]; then
			cmp -s "$tmp/c.out" "$tmp/p.out" || {
				diff "$tmp/c.out" "$tmp/p.out" | head -n 10 | cut -c1-200 >&2
				fail "$(basename "$p") on case $case_id differs from the original"
			}
			for f in "$tmp"/c/*; do
				cmp -s "$f" "$tmp/p/${f##*/}" || fail "$(basename "$p") on case $case_id: ${f##*/} differs"
			done
			[ "$(ls "$tmp/c")" = "$(ls "$tmp/p")" ] || fail "$(basename "$p") on case $case_id: other files left"
		else
			lines=$(wc -l < "$tmp/c.out")
			head -n "$lines" "$tmp/p.out" | cmp -s - "$tmp/c.out" ||
				fail "$(basename "$p") on case $case_id differs before the original was stopped"
			next=$(sed -n "$((lines + 1))p" "$tmp/p.out")
			case $next in
			*' 0 success'* | '') fail "$(basename "$p") on case $case_id: no failure where the original was stopped: '$next'" ;;
			esac
		fi
		n=$((n + 1))
		rm -r "$tmp/p"
	done
	rm -r "$tmp/c"
done
[ "$n" -gt 0 ] || fail "no case was compared ($slow not finished in 10 s)"
echo "corpus microtar: ok ($n differential runs; the original stopped on $stopped cases, $bysan of them by the sanitizers alone; $slow not finished)"
