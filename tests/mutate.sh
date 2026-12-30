#!/bin/sh
# usage: tests/mutate.sh [N|all...]   (make mutate)
# Tests the tests of the escape rules: with GXC_MUTATE=n, gxc doesn't report
# escape error n (src/esc*.c, ecerr(n, ...)), as if that rule were missing
# (all: no escape error; a check test usually breaks several rules).
# Every tests/check/*_fail.gx that gxc then accepts is built with -P and run
# twice: with GX_POOL_DEBUG=1 (freed pools kept: -P sees stores of pointers
# into them) and, if clang is there, with AddressSanitizer (pools really
# freed), and if it has threads, with ThreadSanitizer. Each must fail: a
# provenance panic, a memory error or a race. A program
# that runs clean is a hole in gxc -P (or a check test that is safe after
# all); a rule no test program reaches is a hole in tests/check.
# The three are not equal: -P runs first, and a program only AddressSanitizer
# or ThreadSanitizer caught is one -P missed. tests/mutate.expected lists the
# tests/check programs known to be like that, with the oracle and why. One not
# listed there fails, and so does a listed one that -P now catches with every
# rule off (all). Without clang the listed ones are SKIPPED.
# FUZZ=n adds n programs of tools/fuzz.gx (seeds FROM.., default 1), marked
# as the checker's notes ask (tests/markup.sh, needs python3); those the real
# gxc then rejects for an escape are tried the same way. One that only
# AddressSanitizer catches is a new thing -P misses; one only ThreadSanitizer
# catches is a race, which -P does not look for.
# Exits 2 if a tests/check program ran clean, -P missed one unexpectedly (a
# fuzz program included), a list entry is stale, a worker died or the fuzz
# programs could not be made; else 1 if only fuzz programs ran clean (rules
# stricter than run time needs: the nightly reports it); else 0.
# The programs of each rule run $JOBS at a time (default: one per CPU).
# (mutate.sh --one ID I SRC is a worker: it prints I, its verdict and SRC;
# mutate.sh --seed DIR N another: it leaves DIR/seed-N.gx if that is usable.)
set -u
bin=${GXC:-./gxc}
clang=$(command -v clang || true)
. tests/lib.sh
# rules stricter than run time can see: these break them, but do no harm
# when run (elemaddresc: nothing grows the slice while &xs[i] is held, and
# the arena keeps outgrown arrays; spawn_localptr: the group waits, so the
# local outlives the task; marks_result_esc: the type says the result may be
# &x, but the function it holds makes a new one)
safe=" elemaddresc_fail.gx spawn_localptr_fail.gx marks_result_esc_fail.gx "

# id src: skip (rejected or accepted today), nomain, safe, prov, asan, tsan
# (the oracle that caught it) or clean
one() {
	id=$1 src=$2
	"$bin" "$src" > /dev/null 2>&1 && { echo skip; return; } # not rejected today
	GXC_MUTATE=$id "$bin" -P "$src" > "$tmp/p.c" 2> /dev/null || { echo skip; return; }
	ok=0 built=0
	if cc -std=c11 -w -o "$tmp/p" "$tmp/p.c" -lm -lpthread 2> /dev/null; then
		built=1
		GX_POOL_DEBUG=1 timeout 10 "$tmp/p" > /dev/null 2> "$tmp/err" < /dev/null
		if grep -q ': panic: provenance: ' "$tmp/err"; then ok=prov; fi
	fi
	if [ $ok = 0 ] && [ -n "$clang" ] &&
		clang -std=c11 -w -g -fsanitize=address -o "$tmp/pa" "$tmp/p.c" -lm -lpthread 2> /dev/null; then
		ASAN_OPTIONS=detect_leaks=0 timeout 10 "$tmp/pa" > /dev/null 2> "$tmp/err" < /dev/null
		if grep -q 'ERROR: AddressSanitizer' "$tmp/err"; then ok=asan; fi
	fi
	if [ $ok = 0 ] && [ -n "$clang" ] && grep -q '^#define GXR_THREADS 1' "$tmp/p.c" &&
		clang -std=c11 -w -g -fsanitize=thread -o "$tmp/pt" "$tmp/p.c" -lm -lpthread 2> /dev/null; then
		# a race (parallel work writing what workers share) is no provenance error
		TSAN_OPTIONS=halt_on_error=1 timeout 20 "$tmp/pt" > /dev/null 2> "$tmp/err" < /dev/null
		if grep -q 'WARNING: ThreadSanitizer' "$tmp/err"; then ok=tsan; fi
	fi
	if [ $built = 0 ]; then # no main: nothing to run
		echo nomain
	elif [ $ok = 0 ] && case $safe in *" $(basename "$src") "*) true ;; *) false ;; esac; then
		echo safe
	elif [ $ok != 0 ]; then
		echo $ok
	else
		echo clean
	fi
}

tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
if [ "${1:-}" = --seed ]; then
	mkdir "$tmp/s"
	"$2/fuzz" "$3" > "$tmp/s/seed-$3.gx"
	GXC=$bin sh tests/markup.sh "$tmp/s/seed-$3.gx"
	# only programs rejected for an escape (an error of src/esc*.c)
	if ! "$bin" "$tmp/s/seed-$3.gx" > /dev/null 2>&1 &&
		GXC_MUTATE=all "$bin" "$tmp/s/seed-$3.gx" > /dev/null 2>&1; then
		mv "$tmp/s/seed-$3.gx" "$2/f/"
	fi
	exit 0
fi
if [ "${1:-}" = --one ]; then
	echo "$3 $(one "$2" "$4") $4"
	exit 0
fi

max=$(grep -oh 'ecerr([0-9]*' src/esc*.c | tr -dc '0-9\n' | sort -n | tail -1)
ids=${*:-$(seq 1 "$max") all}
srcs=$(echo tests/check/*_fail.gx)
if [ "${FUZZ:-0}" -gt 0 ]; then
	sh tools/gx -o "$tmp/fuzz" tools/fuzz.gx
	mkdir "$tmp/f"
	command -v python3 > /dev/null || { echo "mutate: FUZZ= needs python3" >&2; exit 2; }
	seq "${FROM:-1}" $((${FROM:-1} + FUZZ - 1)) | xargs -P "$(njobs)" -n 1 sh "$0" --seed "$tmp" ||
		{ echo "mutate: preparing the fuzz programs failed" >&2; exit 2; }
	set -- "$tmp"/f/*.gx
	[ -e "$1" ] || { echo "mutate: none of $FUZZ fuzz programs is rejected for an escape" >&2; exit 2; }
	# about 1 in 3 are (2026-11-28); far fewer means the generator or markup.sh broke
	[ "$FUZZ" -lt 50 ] || [ $(($# * 100)) -ge $((FUZZ * 5)) ] ||
		{ echo "mutate: only $# of $FUZZ fuzz programs are rejected for an escape (under 5%)" >&2; exit 2; }
	echo "fuzz: $# of $FUZZ programs rejected for an escape alone"
	srcs="$srcs $(echo "$tmp"/f/*.gx)"
fi
for src in $srcs; do
	[ -e "$src" ] && echo "$src"
done | awk '{ print NR, $0 }' > "$tmp/srcs"
expected=tests/mutate.expected
[ -f $expected ] || { echo "mutate: no $expected" >&2; exit 2; }
# listed NAME [ORACLE]: the second column is one oracle or several (asan,tsan)
listed() {
	awk -v n="$1" -v o="${2:-}" '$1 == n && (o == "" || index("," $2 ",", "," o ",")) { f = 1 }
		END { exit !f }' $expected
}
holes=0 faults=0
for id in $ids; do
	reached=0 caught=0 clean="" nomain=0 nsafe=0 bad=""
	asan="" tsan="" unexpected="" stale="" skipped=""
	: > "$tmp/verdicts"
	xargs -P "$(njobs)" -n 2 sh "$0" --one "$id" < "$tmp/srcs" >> "$tmp/verdicts" || true
	sort -n "$tmp/verdicts" > "$tmp/sorted"
	while read -r i src; do
		v=$(awk -v i="$i" '$1 == i { print $2 }' "$tmp/sorted")
		case $v in
		skip) ;;
		nomain) nomain=$((nomain + 1)) ;;
		safe) nsafe=$((nsafe + 1)) ;;
		prov | asan | tsan)
			reached=$((reached + 1)) caught=$((caught + 1))
			n=$(basename "$src")
			if [ "$v" = prov ]; then
				[ "$id" = all ] && listed "$n" && stale="$stale $n"
			else
				[ "$v" = asan ] && asan="$asan $n"
				[ "$v" = tsan ] && tsan="$tsan $n"
				case $src,$v in
				tests/check/*) listed "$n" "$v" || unexpected="$unexpected $n($v)" ;;
				*,asan) unexpected="$unexpected $n($v)" ;;
				esac
			fi
			;;
		clean)
			n=$(basename "$src")
			if [ -z "$clang" ] && listed "$n"; then
				skipped="$skipped $n"
			else
				reached=$((reached + 1)) clean="$clean $n"
				case $src in tests/check/*) bad="$bad $n" ;; esac
			fi
			;;
		*) reached=$((reached + 1)) clean="$clean $(basename "$src")(the worker died)"
			bad="$bad $(basename "$src")" ;;
		esac
	done < "$tmp/srcs"
	line=$(grep -n "ecerr($id, " src/esc*.c | head -1 | cut -d: -f1,2)
	[ "$id" = all ] && line=all
	[ "$nomain" = 0 ] || line="$line; $nomain accepted without a main"
	[ "$nsafe" = 0 ] || line="$line; $nsafe safe at run time"
	if [ "$reached" = 0 ]; then
		out="no test runs it"
	else
		out="$caught/$reached caught"
	fi
	[ -z "$asan" ] || out="$out; only AddressSanitizer:$asan"
	[ -z "$tsan" ] || out="$out; only ThreadSanitizer:$tsan"
	if [ -n "$skipped" ]; then
		out="$out; not run (no clang):$skipped"
		sh tests/skip.sh clang "mutate rule $id: the sanitizer verdicts of$skipped" || skipfail=1
	fi
	[ -z "$unexpected" ] || out="$out; MISSED BY -P, not in $expected:$unexpected"
	[ -z "$stale" ] || out="$out; -P catches it now, remove from $expected:$stale"
	[ -z "$clean" ] || out="$out; ran clean:$clean"
	echo "rule $id ($line): $out"
	[ -z "$clean" ] || holes=$((holes + 1))
	[ -z "$bad$unexpected$stale" ] || faults=$((faults + 1))
done
[ "${skipfail:-0}" = 0 ] || exit 2
[ "$faults" = 0 ] || exit 2
[ "$holes" = 0 ]
