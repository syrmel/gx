#!/bin/sh
# make bench [ROWS=10000000] [RUNS=3] [JOBS=cores] [SAVE=file] [BASE=file]:
# timings to compare between commits (not pass/fail).
#   run:     the One Billion Row Challenge on ROWS generated rows: the C
#            reference (tests/bench/1brc.c: one thread, plain C, a fixed
#            yardstick rather than a tuned rival), examples/g1brc
#            (processes) and examples/g1brct (threads) on 1 and JOBS
#            workers; every output must equal the reference's.
#   compile: gxc translating the largest programs to C (ten times
#            each), and building gxc itself with cc -O2 and with tcc.
# Each figure is the best of RUNS, in milliseconds. SAVE writes them as
# "name<TAB>ms" lines; BASE prints a saved file's figures and the ratio
# (now / then) next to them. Honours GXC and CC.
set -eu
rows=${ROWS:-10000000}
runs=${RUNS:-3}
jobs=${JOBS:-$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo 4)}
cc=${CC:-cc}
tcc=${TCC:-tcc}
export GXC=${GXC:-$(pwd)/gxc}
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
: > "$tmp/results"

now_ms() { date +%s%N | cut -c1-13; }

# best NAME CMD...: the best of RUNS wall-clock times of CMD (stdout to $tmp/out)
best() {
	name=$1
	shift
	b=
	i=0
	while [ "$i" -lt "$runs" ]; do
		t0=$(now_ms)
		"$@" > "$tmp/out"
		t=$(($(now_ms) - t0))
		if [ -z "$b" ] || [ "$t" -lt "$b" ]; then b=$t; fi
		i=$((i + 1))
	done
	printf '%s\t%s\n' "$name" "$b" >> "$tmp/results"
}

# ten CMD...: CMD ten times (one compile is a few milliseconds)
ten() {
	for _ in 1 2 3 4 5 6 7 8 9 10; do
		"$@"
	done
}

# same NAME: the last output equals the reference's
same() {
	[ -s "$tmp/ref.out" ] || { echo "bench: $1: the C reference printed nothing: empty would equal empty" >&2; exit 1; }
	if ! cmp -s "$tmp/out" "$tmp/ref.out"; then
		echo "bench: $1 disagrees with the C reference" >&2
		exit 1
	fi
}

echo "bench: building, generating $rows rows" >&2
$cc -std=c11 -pedantic -O2 -Wall -Wextra -Werror -o "$tmp/c1brc" tests/bench/1brc.c
sh tools/gx -o "$tmp/g1brcgen" examples/g1brcgen.gx
sh tools/gx -o "$tmp/g1brc" examples/g1brc.gx
sh tools/gx -o "$tmp/g1brct" examples/g1brct.gx
"$tmp/g1brcgen" "$rows" > "$tmp/rows.txt"
cat "$tmp/rows.txt" > /dev/null # into the page cache

echo "bench: running" >&2
best "1brc C reference, 1 thread" "$tmp/c1brc" "$tmp/rows.txt"
cp "$tmp/out" "$tmp/ref.out"
best "1brc g1brc, 1 process" "$tmp/g1brc" -j 1 "$tmp/rows.txt"
same g1brc
best "1brc g1brct, 1 thread" "$tmp/g1brct" -j 1 "$tmp/rows.txt"
same g1brct
best "1brc g1brc, $jobs processes" "$tmp/g1brc" -j "$jobs" "$tmp/rows.txt"
same g1brc
best "1brc g1brct, $jobs threads" "$tmp/g1brct" -j "$jobs" "$tmp/rows.txt"
same g1brct

echo "bench: compiling" >&2
for src in tools/lsp.gx tools/bind.gx examples/gkv.gx examples/g1brc.gx; do
	lines=$(wc -l < "$src")
	best "gxc $src x10 ($((lines)) lines + imports)" ten "$GXC" "$src"
done
# gxc's sources: src/*.c (the Makefile's SRC; src/runtime/ is the runtime)
best "build gxc, $cc -O2" $cc -std=c11 -O2 -Isrc -o "$tmp/gxc-cc" src/*.c
if command -v "$tcc" > /dev/null; then
	best "build gxc, tcc" "$tcc" -o "$tmp/gxc-tcc" src/*.c
fi

if [ -n "${BASE:-}" ]; then
	awk -F '\t' 'NR == FNR { base[$1] = $2; next }
		{ if ($1 in base && base[$1] > 0)
			printf "%-50s %8d ms %8d ms %6.2fx\n", $1, $2, base[$1], $2 / base[$1]
		  else
			printf "%-50s %8d ms %8s\n", $1, $2, "-" }' "$BASE" "$tmp/results"
else
	awk -F '\t' '{ printf "%-50s %8d ms\n", $1, $2 }' "$tmp/results"
fi
if [ -n "${SAVE:-}" ]; then
	cp "$tmp/results" "$SAVE"
	echo "bench: saved to $SAVE" >&2
fi
