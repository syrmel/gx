#!/bin/sh
# usage: tests/crashfuzz.sh   (make crashfuzz; N=mutants, FROM=first seed, JOBS=)
# Crash-fuzzing of the front end: tests/crashfuzz.py makes a mutant of one of
# the tree's programs (bytes or tokens changed, now and then a depth bomb); gxc,
# built with AddressSanitizer and UBSan, runs it in every mode that reads a
# program (to C, -f, -i, -a, -u, -w, -v, -p, -c, -t). The only oracle: it
# ends with a result (exit 0) or with a diagnostic (exit 1 and something on
# stderr). A signal, a hang (30 s; a 500 KB line of brackets takes the parser about
# a second, ten times that under the sanitizers), any other exit
# status, a sanitizer report or an exit 1 that says nothing is a find, kept as
# fuzz-failures/crash-SEED.gx with the mode and reason beside it.
# Needs clang and python3. A find replays with:
#   python3 -I tests/crashfuzz.py SEED > m.gx; GX_ROOT=$PWD fuzz-corpus/bin/gxc-san MODE m.gx
set -u
n=${N:-2000}
from=${FROM:-1}
command -v clang > /dev/null || exec sh tests/skip.sh clang "crashfuzz needs clang"
command -v python3 > /dev/null || exec sh tests/skip.sh python3 "crashfuzz needs python3"
. tests/lib.sh
if [ "${1:-}" != --one ]; then
	tmp=$(mktemp -d) && [ -d "$tmp" ] || { echo "crashfuzz: mktemp failed" >&2; exit 1; }
	trap 'rm -rf "$tmp"' EXIT
	mkdir -p fuzz-corpus/bin fuzz-failures
	san=fuzz-corpus/bin/gxc-san
	# rebuilt when a source is newer
	if [ ! -x "$san" ] || [ -n "$(find src -name '*.[ch]' -newer "$san" | head -n 1)" ]; then
		clang -std=c11 -g -O1 -w -fsanitize=address,undefined -fno-sanitize-recover=all -Isrc -o "$san" src/*.c || exit 1
	fi
fi
san=$(pwd)/fuzz-corpus/bin/gxc-san
export GX_ROOT=${GX_ROOT:-$(pwd)} ASAN_OPTIONS=detect_leaks=0:exitcode=77 UBSAN_OPTIONS=halt_on_error=1:exitcode=78

one() { # seed
	seed=$1
	t=$tmp/$seed
	mkdir "$t"
	# (an empty mutant is a fair input: seed 332 is one; a failed generator is not)
	if ! python3 -I tests/crashfuzz.py "$seed" > "$t/m.gx"; then
		echo "crashfuzz: seed $seed: the generator failed"
		echo bad > "$tmp/$seed.v"
		rm -rf "$t"
		return 0
	fi
	for mode in "" -f -i -a -u -w -v -p -c -t; do
		if timeout -s KILL "${LIMIT:-30}" "$san" $mode "$t/m.gx" > "$t/out" 2> "$t/err"; then st=0; else st=$?; fi
		why=
		case $st in
		0) ;;
		1) [ -s "$t/err" ] || [ -s "$t/out" ] || why="exit 1 with no diagnostic" ;;
		137) why="hang (${LIMIT:-30} s) or killed" ;;
		*) why="exit status $st" ;;
		esac
		if [ -z "$why" ] && grep -q 'Sanitizer\|runtime error:' "$t/err"; then why="sanitizer report"; fi
		if [ -n "$why" ]; then
			cp "$t/m.gx" "fuzz-failures/crash-$seed.gx"
			{ echo "gxc ${mode:-(to C)}: $why"; head -n 12 "$t/err"; } > "fuzz-failures/crash-$seed.txt"
			echo "FAIL seed $seed (fuzz-failures/crash-$seed.gx), gxc ${mode:-(to C)}: $why"
			echo bad > "$tmp/$seed.v"
			rm -rf "$t"
			return
		fi
	done
	echo ok > "$tmp/$seed.v"
	rm -rf "$t"
}

if [ "${1:-}" = --one ]; then
	tmp=$CRASH_TMP
	one "$2" > "$tmp/$2.log" 2>&1
	exit 0
fi
export CRASH_TMP="$tmp"
[ "$n" -ge 1 ] || { echo "FAIL: crashfuzz: N=$n: no mutant asked for" >&2; exit 1; }
seeds=$(seq "$from" $((from + n - 1)))
echo "$seeds" | xargs -P "$(njobs)" -n 1 sh "$0" --one || true
bad=0
for seed in $seeds; do
	cat "$tmp/$seed.log" 2> /dev/null
	case $(cat "$tmp/$seed.v" 2> /dev/null) in
	ok) ;;
	bad) bad=$((bad + 1)) ;;
	*) echo "FAIL seed $seed: the worker died"; bad=$((bad + 1)) ;;
	esac
done
echo "crashfuzz: $n mutants, $bad finds"
[ "$bad" = 0 ]
