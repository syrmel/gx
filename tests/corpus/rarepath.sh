#!/bin/sh
# lifetime slips on rare and error paths: C under sanitized tests and a fuzzer
# against gxc (LOG-rarepath.md). Without an argument:
# (1) the G forms (carena/g/rare/): gxc refuses each at its // BUG line with
#     the code listed here; with its escape errors off -P panics on the
#     guard's input and runs clean on one that misses the guard (te1 and the
#     T0 forms panic on both: their slip is on every line);
# (2) the C variants (carena/te_rare.c, ini_rare.c) under ASan and UBSan, the
#     arena freeing: each slip reported on its guard's input and not on a
#     miss, the correct builds silent;
# (3) which of them the test inputs find, and how often those reach the guard:
#     a table, printed and not asserted.
# With "fuzz": libFuzzer on every variant, SEEDS (5) runs of FUZZ_SECS (600)
# seconds each, from the test inputs and from nothing, JOBS at a time; the
# runs go to OUT (rarepath.out) and a table is printed. Run it on an idle
# machine: about an hour on 30 cores.
# SKIPPED without the originals (fetch.sh) or without clang with ASan (the
# fuzzer too, for "fuzz"). Honours GXC, CC (the G forms), SANCC, N, TEXTS, SEED.
set -eu
mode=${1:-check}
case $mode in check | fuzz) ;; *) echo "usage: rarepath.sh [fuzz]" >&2; exit 2 ;; esac
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
export GXC=${GXC:-./gxc}
cc=${CC:-cc}
sancc=${SANCC:-$(command -v clang || echo "$cc")}
fail() { echo "FAIL: corpus rarepath: $*" >&2; exit 1; }
here=tests/corpus/carena
in=$here/rare
# the stack check on whichever compiler: clang has it on already, gcc not
export ASAN_OPTIONS=detect_stack_use_after_return=1:detect_leaks=0

# (1) g NAME FILE CODE TRIGGER MISS: MISS is "panics" or "clean"
g() {
	line=$(grep -n '// BUG$' "$2" | cut -d: -f1)
	! "$GXC" "$2" > /dev/null 2> "$tmp/err" || fail "$1: accepted"
	head -n 1 "$tmp/err" | grep -q ".gx:$line:.*\[$3\]" ||
		fail "$1: expected $3 at line $line, got: $(head -n 1 "$tmp/err")"
	GXC_MUTATE=all "$GXC" -P "$2" > "$tmp/g.c" 2> "$tmp/err" || fail "$1: refused by more than an escape rule: $(head -n 1 "$tmp/err")"
	$cc -std=c11 -w -o "$tmp/g" "$tmp/g.c" -lm -lpthread || fail "$1: C"
	! GX_POOL_DEBUG=1 "$tmp/g" "$in/$4" > /dev/null 2> "$tmp/err" || fail "$1: ran clean on $4 with escape errors off"
	grep -q ': panic: provenance: ' "$tmp/err" || fail "$1: no provenance panic on $4: $(head -n 1 "$tmp/err")"
	m=${4%_*}_miss.${4##*.}
	st=0
	GX_POOL_DEBUG=1 "$tmp/g" "$in/$m" > /dev/null 2> "$tmp/err" || st=$?
	if [ "$5" = clean ]; then
		[ $st = 0 ] || fail "$1: on $m, which misses the guard: $(head -n 1 "$tmp/err")"
	else
		grep -q ': panic: provenance: ' "$tmp/err" || fail "$1: expected a panic on $m too"
	fi
	ng=$((ng + 1))
}
if [ $mode = check ]; then
	ng=0
	while read -r name code; do
		case $name in te*) p=te x=txt ;; *) p=ini x=ini ;; esac
		for t in 0 1 2 3 4; do
			case $p$t in
			te0 | ini0) e=true ;;
			te1) e='!ok' ;;
			te2) e='line.len > 120' ;;
			te3) e='line == "reset"' ;;
			te4) e='ok \&\& v > 9007199254740992.0' ;;
			ini1) e='value.len == 0' ;;
			ini2) e='value.len > 100' ;;
			ini3) e='section == "include"' ;;
			ini4) e=again ;;
			esac
			[ "$name$t" != ini30 ] || e=changed
			sed "s/@RARE@/$e/" "$here/g/rare/$name.gxt" > "$tmp/$name-$t.gx"
			trig=${p}_t$t.$x
			miss=clean
			[ $t != 0 ] || { trig=${p}_miss.$x; miss=panics; }
			[ "$name" != te1 ] || miss=panics
			g "$name T$t" "$tmp/$name-$t.gx" "$code" "$trig" $miss
		done
	done <<'G'
te1 E2004
te3 E2035
ini2 E2013
ini3 E2005
G
	while read -r name code; do
		case $name in te_*) trig=te_t3.txt ;; *) trig=ini_t3.ini ;; esac
		g "$name" "$here/g/rare/err_$name.gx" "$code" $trig clean
	done <<'G'
te_or E2004
te_q E2004
te_error E2005
te_defer E2004
te_leave E2004
ini_or E2005
ini_q E2011
ini_error E2005
ini_defer E2013
ini_leave E2005
G
fi

src=${CORPUS_DIR:-${TMPDIR:-/tmp}/corpus-src}
skip() { cause=$1; shift; exec sh tests/skip.sh "$cause" "corpus rarepath${ng:+, C ($ng G forms ok)}: $*"; }
sh tests/corpus/fetch.sh "$src" > "$tmp/fetch.out" 2>&1 || {
	rc=$?
	cat "$tmp/fetch.out" >&2
	[ "$rc" = 3 ] || exit 1 # a changed pinned file is a failure; only no network is a skip
	skip network "the originals are not available (tests/corpus/fetch.sh needs the network once)"
}
te=$src/tinyexpr
ini=$src/inih
san='-g -O1 -fsanitize=address,undefined -fno-sanitize-recover=all -DARENA_FREE'
[ $mode = check ] || san="$san -fsanitize=fuzzer -DFUZZ"
echo 'int LLVMFuzzerTestOneInput(const char *d, unsigned long n) { (void)d; (void)n; return 0; }' > "$tmp/t.c"
[ $mode = fuzz ] || echo 'int main(void) { return 0; }' > "$tmp/t.c"
# shellcheck disable=SC2086
$sancc $san -o "$tmp/t" "$tmp/t.c" 2> /dev/null || skip asan "$sancc cannot build with these sanitizers"

# build PROG BUG TIER
build() {
	if [ "$1" = te ]; then
		# shellcheck disable=SC2086
		$sancc -w -ffp-contract=off $san -DBUG="$2" -DTIER="$3" -I"$te" -I"$here" -o "$tmp/$1$2-$3" "$here/te_rare.c" -lm
	else
		# shellcheck disable=SC2086
		$sancc -w $san -DBUG="$2" -DTIER="$3" -I"$ini" -I"$here" -o "$tmp/$1$2-$3" "$here/ini_rare.c" "$ini/ini.c"
	fi || fail "$1 bug $2 tier $3: build"
}
python3 -I tests/corpus/ref/tegen.py "$te/smoke.c" "${SEED:-1}" "${N:-3000}" "$tmp/exprs"
mkdir "$tmp/t.d"
python3 -I tests/corpus/ref/inigen.py "${SEED:-1}" "${TEXTS:-200}" "$tmp/t.d"
cp "$ini"/tests/*.ini "$tmp/t.d/"

if [ $mode = check ]; then
	# (2) the correct builds on every guard's input and on the tests
	n2=0
	for p in te ini; do
		[ $p = te ] && { bugs='1 3' x=txt; } || { bugs='2 3' x=ini; }
		for t in 0 1 2 3 4; do
			build $p 0 $t
			for f in "$in/${p}"_*; do
				"$tmp/${p}0-$t" "$f" > /dev/null 2> "$tmp/err" || fail "$p correct T$t on $f: $(grep -m 1 ERROR "$tmp/err")"
			done
			for b in $bugs; do
				build $p $b $t
				trig=$in/${p}_t$t.$x
				[ $t != 0 ] || trig=$in/${p}_miss.$x
				! "$tmp/$p$b-$t" "$trig" > /dev/null 2> "$tmp/err" || fail "$p$b T$t: nothing reported on $trig"
				grep -q 'ERROR: AddressSanitizer' "$tmp/err" || fail "$p$b T$t: not AddressSanitizer: $(head -n 1 "$tmp/err")"
				[ $t = 0 ] || "$tmp/$p$b-$t" "$in/${p}_miss.$x" > /dev/null 2> "$tmp/err" || fail "$p$b T$t: reported on an input that misses the guard"
				n2=$((n2 + 1))
			done
		done
	done
	# (3)
	printf '%-8s %-4s %-26s %s\n' bug tier 'the tests find' 'inputs reaching the guard'
	found=0
	for p in te ini; do
		[ $p = te ] && bugs='1 3' || bugs='2 3'
		for t in 0 1 2 3 4; do
			if [ $p = te ]; then
				"$tmp/te0-$t" "$tmp/exprs" > "$tmp/ok.out" 2> "$tmp/err" || fail "te correct T$t on the tests: $(grep -m 1 ERROR "$tmp/err")"
				reach="$(grep -c '^rare$' "$tmp/ok.out" || :) of $(wc -l < "$tmp/exprs") lines"
			else
				r=0 all=0
				for f in "$tmp"/t.d/*.ini; do
					"$tmp/ini0-$t" "$f" > "$tmp/ok.out" 2> "$tmp/err" || fail "ini correct T$t on $f: $(grep -m 1 ERROR "$tmp/err")"
					! grep -q '^rare$' "$tmp/ok.out" || r=$((r + 1))
					all=$((all + 1))
				done
				reach="$r of $all texts"
			fi
			for b in $bugs; do
				k=-
				if [ $p = te ]; then
					"$tmp/te$b-$t" "$tmp/exprs" > /dev/null 2> "$tmp/err" ||
						k=$(sed -n 's/.*ERROR: AddressSanitizer: \([a-zA-Z0-9_-]*\).*/\1/p' "$tmp/err" | head -n 1)
				else
					for f in "$tmp"/t.d/*.ini; do
						"$tmp/ini$b-$t" "$f" > /dev/null 2> "$tmp/err" || {
							k=$(sed -n 's/.*ERROR: AddressSanitizer: \([a-zA-Z0-9_-]*\).*/\1/p' "$tmp/err" | head -n 1)
							break
						}
					done
				fi
				[ -n "$k" ] || fail "$p$b T$t: failed on the tests without a report: $(head -n 1 "$tmp/err")"
				[ "$k" = - ] || [ $t = 0 ] || found=$((found + 1))
				printf '%-8s %-4s %-26s %s\n' "$p$b" "T$t" "$k" "$reach"
			done
		done
	done
	echo "corpus rarepath: ok ($ng G forms, $n2 C slips on their inputs; the tests find $found of 16 guarded slips)"
	exit 0
fi

# fuzz
secs=${FUZZ_SECS:-600}
seeds=${SEEDS:-5}
jobs=${JOBS:-$(($(nproc) - 2))}
[ "$jobs" -ge 1 ] || jobs=1
out=${OUT:-rarepath.out}
mkdir -p "$out.d"
: > "$out"
mkdir "$tmp/seed-te" "$tmp/seed-ini"
split -l 20 -a 3 "$tmp/exprs" "$tmp/seed-te/e"
cp "$tmp"/t.d/*.ini "$tmp/seed-ini/"
: > "$tmp/jobs"
for p in te ini; do
	[ $p = te ] && bugs='1 3' || bugs='2 3'
	build $p 0 5
	variants="0-5"
	for t in 0 1 2 3 4; do
		for b in $bugs; do
			build $p $b $t
			variants="$variants $b-$t"
		done
	done
	for v in $variants; do
		for from in seeded empty; do
			s=1
			while [ $s -le "$seeds" ]; do
				echo "$p $v $from $s" >> "$tmp/jobs"
				s=$((s + 1))
			done
		done
	done
done
cat > "$tmp/job.sh" <<'JOB'
# job.sh TMP OUT SECS PROG VARIANT FROM SEED: one fuzzer run, one line
tmp=$1 out=$2 secs=$3 p=$4 v=$5 from=$6 s=$7
d=$tmp/run/$p$v-$from-$s
mkdir -p "$d/corpus"
[ "$from" = empty ] || cp "$tmp/seed-$p"/* "$d/corpus/"
read -r t0 _ < /proc/uptime
st=0
"$tmp/$p$v" -seed="$s" -max_total_time="$secs" -max_len=4096 -timeout=10 -detect_leaks=0 \
	-artifact_prefix="$d/" -print_final_stats=1 "$d/corpus" > "$d/log" 2>&1 || st=$?
read -r t1 _ < /proc/uptime
k=-
if [ $st != 0 ]; then
	k=$(sed -n 's/.*ERROR: AddressSanitizer: \([a-zA-Z0-9_-]*\).*/\1/p' "$d/log" | head -n 1)
	[ -n "$k" ] || k=other
	mkdir -p "$out.d/$p$v-$from-$s"
	tail -n 60 "$d/log" > "$out.d/$p$v-$from-$s/log"
	for a in "$d"/crash-* "$d"/timeout-* "$d"/oom-*; do
		[ ! -f "$a" ] || cp "$a" "$out.d/$p$v-$from-$s/"
	done
fi
runs=$(sed -n 's/^stat::number_of_executed_units: *//p' "$d/log" | tail -n 1)
echo "$p $v $from $s $k $(awk -v a="$t0" -v b="$t1" 'BEGIN { printf "%.2f", b - a }') ${runs:-0}" >> "$out"
rm -rf "$d"
JOB
echo "corpus rarepath: $(wc -l < "$tmp/jobs") fuzzer runs of up to ${secs}s, $jobs at a time, into $out"
xargs -n 4 -P "$jobs" sh "$tmp/job.sh" "$tmp" "$out" "$secs" < "$tmp/jobs"
[ "$(wc -l < "$out")" = "$(wc -l < "$tmp/jobs")" ] || fail "runs missing from $out"
# found out of SEEDS, and the median time to the report (a run without one
# counts as the longest; "-" when half or more have none)
sort -k1,1 -k2,2 -k3,3r -k6,6n "$out" | awk '
	function flush() {
		if (key == "") return
		m = (n % 2) ? t[(n + 1) / 2] : (t[n / 2] == "-" || t[n / 2 + 1] == "-") ? "-" : (t[n / 2] + t[n / 2 + 1]) / 2
		printf "%-22s found %d of %d, median %s%s\n", key, f, n, m, other ? ", " other " of another kind" : ""
	}
	{ k = $1 $2 " " $3 }
	k != key { flush(); key = k; n = f = other = miss = 0; split("", t) }
	{ if ($5 == "-") miss++; else { f++; t[f] = $6; if ($5 == "other") other++ } n++
	  for (i = f + 1; i <= n; i++) t[i] = "-" }
	END { flush() }'
echo "corpus rarepath: fuzz done ($out; reports in $out.d)"
