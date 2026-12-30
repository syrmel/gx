#!/bin/sh
# make irbench: instructions executed (callgrind's Ir) by a few programs, a
# number that doesn't vary from run to run as times do, so a change that
# makes G's generated code slower shows as a rise. Compared with
# tests/irbench.tsv (name, Ir): fails on a rise of more than LIMIT percent
# (2), says so on a fall. Counts belong to one compiler and libc: after
# changing either, or on purpose, refresh the file with
#
#   make irbench SAVE=1
#
# Programs, each in G and, where tests/compare has one, in C beside it (rows
# g/NAME and c/NAME; the table says G's instructions over C's, which does
# not move with the machine's load as times do):
#   trees, nbody, fannkuch, spectral   tests/compare, at small sizes
#   wordfreq      string-keyed map: tests/compare/wordfreq on 100,000 words
#   1brc          examples/g1brct on 100,000 rows, 1 worker
#   book          the order book (slab[T] in G) on 20,000 orders
# and in G alone:
#   book-map      maps of structs: tests/book/map.gx on the same orders
#   scheme-fib20  examples/gscheme on (fib 20): slab, map, borrows and !T
#   result        !T of ten words: tests/irbench/result.gx
# Only a rise of a g/ row fails (more than LIMIT, 2%; scheme-fib20 5%); a c/ row moves with the C compiler.
# Needs valgrind and cc. Honours GXC, CC and LIMIT.
set -eu
limit=${LIMIT:-2}
save=${SAVE:-}
export GXC=${GXC:-$(pwd)/gxc} GX_HASH_SEED=1
cc=${CC:-cc}
command -v valgrind > /dev/null || { echo "irbench: needs valgrind" >&2; exit 1; }
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
base=${IRBASE:-tests/irbench.tsv} # (IRBASE: another saved file, for tests/breakchecks.sh)
: > "$tmp/now"

# ir NAME PROGRAM [ARGS...] [IN=file]: run under callgrind, record Ir. The
# hash key is fixed (GX_HASH_SEED), so a second run must count the same:
# if not, something else varies and the numbers can't be trusted.
ir() {
	name=$1
	prog=$2
	shift 2
	first=
	for _ in 1 2; do
		valgrind --tool=callgrind --callgrind-out-file="$tmp/cg.out" "$prog" "$@" \
			> /dev/null 2> "$tmp/vg.err" < "${IN:-/dev/null}" || { cat "$tmp/vg.err" >&2; echo "irbench: $name failed" >&2; exit 1; }
		n=$(sed -n 's/^==[0-9]*== Collected : \([0-9]*\).*/\1/p' "$tmp/vg.err")
		[ -n "$n" ] || { cat "$tmp/vg.err" >&2; echo "irbench: $name: no Collected line" >&2; exit 1; }
		[ -z "$first" ] || [ "$n" = "$first" ] || { echo "irbench: $name counted $first, then $n: not repeatable" >&2; exit 1; }
		first=$n
	done
	printf '%s\t%s\n' "$name" "$n" >> "$tmp/now"
	echo "irbench: $name $n" >&2
}

cflags="-O2 -Wall -Wextra -Werror"
dir=tests/compare
gx() { sh tools/gx -o "$tmp/$1" "$2"; }
cc_() { $cc $cflags -o "$tmp/$1" "$dir/$2" -lm -lpthread; }
# pair NAME GSRC CSRC ARGS...: both built, both counted (stdin: IN)
pair() {
	nm=$1 gsrc=$2 csrc=$3
	shift 3
	gx "g_$nm" "$gsrc"
	cc_ "c_$nm" "$csrc"
	ir "g/$nm" "$tmp/g_$nm" "$@"
	ir "c/$nm" "$tmp/c_$nm" "$@"
}

gx gscheme examples/gscheme/gscheme.gx
gx result tests/irbench/result.gx
gx bookmap tests/book/map.gx
gx bookgen tests/book/gen.gx
gx 1brcgen examples/g1brcgen.gx
cc_ wordgen wordgen.c
"$tmp/wordgen" 100000 > "$tmp/words.txt"
"$tmp/bookgen" 20000 > "$tmp/book.in"
"$tmp/1brcgen" 100000 > "$tmp/rows.txt"

pair trees "$dir/trees.gx" trees.c 12
pair nbody "$dir/nbody.gx" nbody.c 200000
pair fannkuch "$dir/fannkuch.gx" fannkuch.c 9
pair spectral "$dir/spectral.gx" spectral.c 300
pair wordfreq "$dir/wordfreq.gx" wordfreq.c "$tmp/words.txt"
pair 1brc examples/g1brct.gx 1brc.c -j 1 "$tmp/rows.txt"
IN=$tmp/book.in pair book tests/book/slab.gx book.c -q
IN=$tmp/book.in ir book-map "$tmp/bookmap" -q
ir scheme-fib20 "$tmp/gscheme" tests/irbench/fib20.scm
ir result "$tmp/result"

# IRTSV=file: this run's counts, kept (the nightly's); IRMD=file: the table
# below as Markdown, for compare.md
[ -z "${IRTSV:-}" ] || cp "$tmp/now" "$IRTSV"
if [ -n "$save" ]; then
	cp "$tmp/now" "$base"
	echo "irbench: saved $base"
	exit 0
fi
[ -r "$base" ] || { echo "irbench: no $base (make irbench SAVE=1)" >&2; exit 1; }
st=0
awk -F'\t' -v limit="$limit" '
	NR == FNR { old[$1] = $2; next }
	!($1 in old) { printf "irbench: %s: not in the saved file\n", $1; bad = 1; next }
	{
		seen[$1] = 1
		d = ($2 - old[$1]) * 100 / old[$1]
		lim = ($1 == "scheme-fib20" && limit < 5) ? 5 : limit # a proof of concept: 5%
		printf "irbench: %-14s %14d  %+.2f%%\n", $1, $2, d
		if (d > lim) { printf "FAIL: irbench: %s is %.2f%% more instructions (limit %s%%)\n", $1, d, lim; bad = 1 }
		else if (d < -50) { printf "FAIL: irbench: %s fell by %.2f%%: more likely it ran nothing than got twice as fast (if real: make irbench SAVE=1)\n", $1, -d; bad = 1 }
		else if (d < -lim) printf "irbench: %s fell by %.2f%%: save it (make irbench SAVE=1)\n", $1, -d
	}
	END {
		for (k in old) if (!(k in seen)) { printf "FAIL: irbench: %s is in the saved file and was not measured\n", k; bad = 1 }
		exit bad
	}
' "$base" "$tmp/now" || st=1
# G's instructions over C's, in the order of the benchmarks
echo "irbench: G over C (instructions)"
awk -F'\t' '
	{ ir[$1] = $2; order[++n] = $1 }
	END {
		for (i = 1; i <= n; i++) {
			k = order[i]
			if (k ~ /^g\// && (("c/" substr(k, 3)) in ir))
				printf "irbench:   %-10s %6.2fx  (%d / %d)\n", substr(k, 3), ir[k] / ir["c/" substr(k, 3)], ir[k], ir["c/" substr(k, 3)]
		}
	}
' "$tmp/now"
if [ -n "${IRMD:-}" ]; then
	awk -F'\t' '
		{ ir[$1] = $2; order[++n] = $1 }
		END {
			print "| Instructions (`make irbench`, valgrind) | G | C | G/C |"
			print "|---|---:|---:|---:|"
			for (i = 1; i <= n; i++) {
				k = order[i]
				if (k ~ /^g\// && (("c/" substr(k, 3)) in ir))
					printf "| %s | %.1f M | %.1f M | %.2fx |\n", substr(k, 3), ir[k] / 1e6, ir["c/" substr(k, 3)] / 1e6, ir[k] / ir["c/" substr(k, 3)]
				else if (k !~ /^[gc]\//)
					printf "| %s (G only) | %.1f M | - | - |\n", k, ir[k] / 1e6
			}
		}
	' "$tmp/now" > "$IRMD"
fi
if [ "$st" = 0 ]; then
	echo "irbench: ok: no G row more than ${limit}% up on $base"
fi
exit $st
