#!/bin/sh
# usage: tests/difffuzz.sh   (make difffuzz; N=programs, FROM=first seed)
# Differential testing of the generated C: each program of tests/difffuzz.py
# is compiled by gxc once and built with cc -O0, cc -O2, clang -O2, clang with
# UBSan and tcc (those installed); every build must print the same output and
# exit the same way, and UBSan must report nothing. C leaves the order of
# evaluation open in places; G doesn't, so a difference is a gxc bug (or a C
# compiler's). Failures are kept in fuzz-failures/diff-SEED.gx. Needs python3.
# BUILDS='cc -O0|cc -O3 -march=native' picks the builds.
# GEN=lang takes the programs from tools/fuzz.gx instead (structs, enums,
# match, maps, slabs, lists, strings, options, interfaces, tasks; the marks
# written by tests/markup.sh): most are refused by the checker on purpose,
# those it accepts are built and compared, and the number refused is not a
# failure, unless a run of 50 or more compares under MINOK percent (default
# 3): it would be checking nothing. Seeds are the same as fuzz.sh's.
# KEPT=dir runs the programs kept in dir (NAME.gx: past failures, fixed)
# through the same builds instead of generated ones (make check:
# tests/difffuzz).
set -u
n=${N:-200}
from=${FROM:-1}
bin=${GXC:-./gxc}
if [ "${1:-}" != --one ]; then
	tmp=$(mktemp -d)
	trap 'rm -rf "$tmp"' EXIT
fi
builds="cc -O0|cc -O2|cc -O3 -flto"
command -v clang > /dev/null && builds="$builds|clang -O2|clang -O1 -fsanitize=undefined -fno-sanitize-recover=all"
command -v tcc > /dev/null && builds="$builds|tcc"
builds=${BUILDS:-$builds} # '|'-separated compiler commands
. tests/lib.sh
# Seeds run $JOBS at a time (default: one per CPU). (difffuzz.sh --one SEED
# is a worker: it writes its verdict into $DIFF_TMP.)
# gcc 14 folds 0.0 + -x to -x, so it prints -0 where clang prints 0 (a C
# compiler's bug, seed 20773017388): a lone -0 is compared as 0.
sz() { sed -E 's/(^|[^0-9.eE+-])-0($|[^0-9.eE])/\10\2/g' "$1"; }
one() { # seed
	seed=$1
	t=$tmp/$seed
	mkdir "$t"
	if [ -n "${KEPT:-}" ]; then
		cp "$KEPT/$seed.gx" "$t/p.gx"
	elif [ "${GEN:-}" = lang ]; then
		"$tmp/fuzz" "$seed" > "$t/p.gx"
		GXC=$bin sh tests/markup.sh "$t/p.gx"
	else
		python3 -I tests/difffuzz.py "$seed" > "$t/p.gx"
	fi
	if ! "$bin" "$t/p.gx" > "$t/p.c" 2> "$t/err"; then
		if [ "${GEN:-}" = lang ] && grep -q ': error: ' "$t/err"; then
			echo refused > "$tmp/$seed.v" # the checker's verdict on a program made to be refused
			return
		fi
		# a generator bug (or gxc crashing): say so, but go on
		echo "gxc rejected seed $seed: $(grep -m1 'error' "$t/err")"
		echo rejected > "$tmp/$seed.v"
		return
	fi
	first="" verdict=""
	IFS='|'
	for b in $builds; do
		unset IFS
		# shellcheck disable=SC2086
		if ! $b -std=c11 -w -o "$t/p" "$t/p.c" -lm -lpthread 2> "$t/cc"; then
			verdict="$b: build failed: $(head -1 "$t/cc")"
			break
		fi
		if lim "$t/p" > "$t/out" 2>&1; then st=0; else st=$?; fi
		if [ "$st" -eq 124 ]; then
			verdict="$b: hangs (time limit, ${LIMIT:-60} s)"
			break
		fi
		echo "exit $st" >> "$t/out"
		if grep -q 'runtime error' "$t/out"; then
			verdict="$b: $(grep -m1 'runtime error' "$t/out")"
			break
		fi
		if [ -z "$first" ]; then
			first=$b
			cp "$t/out" "$t/want"
		elif ! { sz "$t/want" > "$t/want.z"; sz "$t/out" > "$t/out.z"; cmp -s "$t/want.z" "$t/out.z"; }; then
			verdict="$first and $b differ: $(diff "$t/want" "$t/out" | sed -n 2p)"
			break
		fi
		IFS='|'
	done
	unset IFS
	if [ -n "$verdict" ] && [ "${verdict#cc -O0 and cc -O2 differ}" != "$verdict" ] &&
		grep -q "^$seed	" tests/difffuzz.known 2> /dev/null; then
		echo "known seed $seed: $verdict ($(grep "^$seed	" tests/difffuzz.known | cut -f2))"
		verdict=""
	elif [ -z "$verdict" ] && grep -q "^$seed	" tests/difffuzz.known 2> /dev/null; then
		echo "NOTE seed $seed agrees now: remove it from tests/difffuzz.known"
	fi
	if [ -n "$verdict" ]; then
		mkdir -p fuzz-failures
		cp "$t/p.gx" "fuzz-failures/diff-$seed.gx"
		echo "FAIL seed $seed (fuzz-failures/diff-$seed.gx): $verdict"
		echo bad > "$tmp/$seed.v"
	else
		echo ok > "$tmp/$seed.v"
	fi
	rm -rf "$t"
}

if [ "${1:-}" = --one ]; then
	tmp=$DIFF_TMP
	one "$2" > "$tmp/$2.log" 2>&1
	exit 0
fi
if [ "${GEN:-}" = lang ] && [ "${1:-}" != --one ]; then
	GXC=$bin sh tools/gx -o "$tmp/fuzz" tools/fuzz.gx || exit 1
fi
export DIFF_TMP="$tmp" BUILDS="$builds" KEPT="${KEPT:-}" GEN="${GEN:-}"
if [ -n "${KEPT:-}" ]; then
	seeds=$(cd "$KEPT" && ls -- *.gx | sed 's/\.gx$//')
else
	seeds=$([ "$n" -le 0 ] || seq "$from" $((from + n - 1))) # BSD seq counts down
fi
n=$(printf '%s\n' "$seeds" | grep -c .) || true # (an empty list is 0, as echo and wc -l would say 1)
[ "$n" -gt 0 ] || { echo "FAIL: difffuzz: no programs asked for (N=${N:-}, KEPT=${KEPT:-})" >&2; exit 1; }
echo "$seeds" | xargs -P "$(njobs)" -n 1 sh "$0" --one || true # a worker that died: below
ok=0 bad=0 rejected=0 refused=0
for seed in $seeds; do
	cat "$tmp/$seed.log" 2>/dev/null
	case $(cat "$tmp/$seed.v" 2>/dev/null) in
	ok) ok=$((ok + 1)) ;;
	rejected) rejected=$((rejected + 1)) ;;
	refused) refused=$((refused + 1)) ;;
	bad) bad=$((bad + 1)) ;;
	*) echo "FAIL seed $seed: the worker died"; bad=$((bad + 1)) ;;
	esac
done
few=0
if [ "${GEN:-}" = lang ] && [ -z "${KEPT:-}" ] && [ "$n" -ge 10 ] && [ $((ok * 100)) -lt $((n * ${MINOK:-3})) ]; then
	echo "FAIL: difffuzz: only $ok of $n programs compared (under ${MINOK:-3}%): the generator, markup.sh or gxc broke"
	few=1
fi
if [ $((ok + bad + rejected + refused)) -ne "$n" ]; then
	echo "FAIL: difffuzz: $((ok + bad + rejected + refused)) verdicts for $n programs"
	few=1
fi
echo "difffuzz: $n programs, $ok agree, $bad failed, $rejected rejected by gxc$([ "$refused" -gt 0 ] && echo ", $refused refused by the checker (not run)")"
[ "$bad" = 0 ] && [ "$rejected" = 0 ] && [ $few = 0 ]
