#!/bin/sh
# usage: tests/longnames.sh   (make check-longnames; PER=, LIMIT=, JOBS=)
# Every error path that puts a name in a message, with names at the longest
# the language allows (E0086: 255 bytes). tests/longnames.py grows the names of
# each tests/{parse,check}/*_fail.gx program; gxc, built with ASan and UBSan,
# checks each variant (-c). It may accept or refuse; a sanitizer report, a
# signal, a hang or an exit other than 0 or 1 is a find, kept in fuzz-failures/.
# (iface_list wrote past a 512-byte buffer for names like these, 2026-11-09.)
# Needs clang and python3.
set -u
command -v clang > /dev/null || exec sh tests/skip.sh clang "longnames needs clang"
command -v python3 > /dev/null || exec sh tests/skip.sh python3 "longnames needs python3"
. tests/lib.sh
if [ "${1:-}" != --one ]; then
	tmp=$(mktemp -d) && [ -d "$tmp" ] || { echo "longnames: mktemp failed" >&2; exit 1; }
	trap 'rm -rf "$tmp"' EXIT
	mkdir -p fuzz-corpus/bin fuzz-failures
	san=fuzz-corpus/bin/gxc-san
	if [ ! -x "$san" ] || [ -n "$(find src -name '*.[ch]' -newer "$san" | head -n 1)" ]; then
		clang -std=c11 -g -O1 -w -fsanitize=address,undefined -fno-sanitize-recover=all -Isrc -o "$san" src/*.c || exit 1
	fi
fi
san=$(pwd)/fuzz-corpus/bin/gxc-san
export GX_ROOT=${GX_ROOT:-$(pwd)} ASAN_OPTIONS=detect_leaks=0:exitcode=77 UBSAN_OPTIONS=halt_on_error=1:exitcode=78
one() { # file
	f=$1
	if timeout -s KILL "${LIMIT:-30}" "$san" -c "$f" > /dev/null 2> "$f.err"; then st=0; else st=$?; fi
	why=
	case $st in
	0 | 1) ;;
	*) why="exit status $st" ;;
	esac
	if [ -z "$why" ] && grep -q 'Sanitizer\|runtime error:' "$f.err"; then why="sanitizer report"; fi
	if [ -n "$why" ]; then
		b=$(basename "$f")
		cp "$f" "fuzz-failures/longnames-$b"
		{ echo "gxc -c: $why"; head -n 12 "$f.err"; } > "fuzz-failures/longnames-${b%.gx}.txt"
		echo "FAIL $b: $why (fuzz-failures/longnames-$b)"
		return 1
	fi
}
if [ "${1:-}" = --one ]; then
	one "$2"
	exit $?
fi
n=$(python3 -I tests/longnames.py "$tmp" "${PER:-4}") || { echo "longnames: FAIL: generator failed" >&2; exit 1; }
[ "$n" -ge 100 ] || { echo "longnames: FAIL: only $n variants (the generator lost its inputs?)" >&2; exit 1; }
bad=0
ls "$tmp"/*.gx | xargs -P "$(njobs)" -n 1 sh "$0" --one || bad=1
[ "$bad" = 0 ] || { echo "longnames: FAILURES above" >&2; exit 1; }
echo "longnames: $n variants, 0 finds"
