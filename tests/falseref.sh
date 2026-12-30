#!/bin/sh
# usage: tests/falseref.sh GEN [N [FROM]]   (make falseref)
# How many of the programs gxc refuses for memory would have run clean? GEN:
#   frgen    tests/frgen.py: request-shaped programs
#   plain    the same without the shapes made to be hard for a checker
#   fuzz     tools/fuzz.gx: the soundness generator, made to provoke escapes
#   DIR      the *.gx of a directory as they are (no marks added): a check of
#            the harness itself on tests/check, say
# Each generated program gets the marks the messages ask for (markup.sh), as a
# programmer would write them, and is then one of:
#   accepted     run with -P and GX_POOL_DEBUG, with AddressSanitizer, and with
#                ThreadSanitizer if it has threads: anything found is a HOLE
#                (the program is kept in fuzz-failures/, the run fails)
#   refused for an escape (gxc accepts it with GXC_MUTATE=all), run the same
#   ways with the escape errors off:
#     read       ASan or TSan finds a memory error
#     stored     only -P: a value stored where it outlives its pool, which
#                nothing read after
#     clean      nothing: a false refusal, as far as one run can tell
#   other        refused by a rule with no switch (exclusivity, a mark that
#                markup could not add, a type error): counted by code, not run
#   nomain       DIR only: nothing to run
# The false-refusal share is clean / (accepted + clean). Needs clang with
# sanitizer runtimes. N programs (200) from seed FROM (1), JOBS at a time.
# Honours GXC; OUT=FILE keeps one line per program: seed, class, codes, shapes.
# (falseref.sh --one SEED is a worker.)
set -eu
here=$(cd "$(dirname "$0")/.." && pwd)
. "$here/tests/lib.sh"
export GXC=${GXC:-$here/gxc}

# harm WITH-P.c WITHOUT.c: sets p, asan, tsan to 1 for each run that finds
# something, and st to the status of the first run; fails if C doesn't compile
harm() {
	p=0 asan=0 tsan=0 st=0
	cc -std=c11 -w -o "$d/dbg" "$1" -lm -lpthread || return 1
	GX_POOL_DEBUG=1 timeout 10 "$d/dbg" > /dev/null 2> "$d/err" < /dev/null || st=$?
	! grep -q ': panic: provenance: ' "$d/err" || p=1
	# without -P's panics: what is really read after it is freed
	clang -std=c11 -w -g -fsanitize=address -o "$d/asan" "$2" -lm -lpthread || return 1
	ASAN_OPTIONS=detect_leaks=0:detect_stack_use_after_return=1 timeout 20 "$d/asan" > /dev/null 2> "$d/err" < /dev/null || true
	! grep -q 'ERROR: AddressSanitizer' "$d/err" || asan=1
	if grep -q '^#define GXR_THREADS 1' "$2"; then
		clang -std=c11 -w -g -fsanitize=thread -o "$d/tsan" "$2" -lm -lpthread || return 1
		TSAN_OPTIONS=halt_on_error=1 timeout 30 "$d/tsan" > /dev/null 2> "$d/err" < /dev/null || true
		! grep -q 'WARNING: ThreadSanitizer' "$d/err" || tsan=1
	fi
}

one() { # seed: prints "seed class codes shapes..."
	d=$tmp/w$1
	mkdir "$d"
	shapes=
	case $gen in
	frgen) python3 -I "$here/tests/frgen.py" "$1" > "$d/p.gx" ;;
	plain) python3 -I "$here/tests/frgen.py" "$1" plain > "$d/p.gx" ;;
	fuzz) "$tmp/fuzz" "$1" > "$d/p.gx" ;;
	*) cp "$(sed -n "${1}p" "$tmp/files")" "$d/p.gx" ;;
	esac
	if [ "$gen" = frgen ] || [ "$gen" = plain ]; then
		shapes=$(sed -n '1s,^// frgen: ,,p' "$d/p.gx")
	fi
	if [ "$gen" != dir ]; then
		sh "$here/tests/markup.sh" "$d/p.gx"
		src=$d/p.gx
	else
		src=$(sed -n "${1}p" "$tmp/files") # in place, for its imports
		shapes=$(basename "$src")
	fi
	if "$GXC" -P "$src" > "$d/p.c" 2> "$d/gxc.err"; then
		if ! grep -q '^int main' "$d/p.c"; then
			echo "$1 nomain - $shapes"
		elif "$GXC" "$src" > "$d/q.c" 2> /dev/null && harm "$d/p.c" "$d/q.c"; then
			if [ "$p$asan$tsan" = 000 ]; then
				if [ "$gen" != dir ] && [ $st != 0 ]; then
					echo "$1 broken status$st $shapes"
				else
					echo "$1 accepted - $shapes"
				fi
			else
				cp "$d/p.gx" "$here/fuzz-failures/falseref-$gen-$1.gx"
				echo "$1 HOLE P$p.asan$asan.tsan$tsan $shapes"
			fi
		else
			echo "$1 broken cc $shapes"
		fi
	else
		codes=$(sed -n 's/.*: error: .*\[\(E[0-9]*\)\]$/\1/p' "$d/gxc.err" | sort -u | paste -s -d , -)
		[ -n "$codes" ] || codes=crash
		if GXC_MUTATE=all "$GXC" -P "$src" > "$d/p.c" 2> "$d/mut.err" && GXC_MUTATE=all "$GXC" "$src" > "$d/q.c" 2> /dev/null; then
			if ! grep -q '^int main' "$d/p.c"; then
				echo "$1 nomain $codes $shapes"
			elif harm "$d/p.c" "$d/q.c"; then
				if [ "$asan$tsan" != 00 ]; then
					echo "$1 read $codes $shapes"
				elif [ $p = 1 ]; then
					echo "$1 stored $codes $shapes"
				elif [ "$gen" != dir ] && [ $st != 0 ]; then
					echo "$1 broken status$st $shapes" # a panic of the program's own
				else
					echo "$1 clean $codes $shapes"
				fi
			elif [ "$gen" = dir ]; then
				echo "$1 nomain $codes $shapes" # C the test never meant to build
			else
				echo "$1 broken cc $shapes"
			fi
		else
			left=$(sed -n 's/.*: error: .*\[\(E[0-9]*\)\]$/\1/p' "$d/mut.err" | sort -u | paste -s -d , -)
			echo "$1 other ${left:-crash} $shapes"
		fi
	fi
	rm -rf "$d"
}

if [ "${1:-}" = --one ]; then
	gen=$FALSEREF_GEN tmp=$FALSEREF_TMP
	one "$2"
	exit 0
fi

[ $# -ge 1 ] || { sed -n '2,/^set/p' "$0" | sed '$d' >&2; exit 2; }
gen=$1 n=${2:-200} from=${3:-1}
command -v clang > /dev/null || exec sh tests/skip.sh clang "falseref needs clang"
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
mkdir -p "$here/fuzz-failures"
case $gen in
frgen | plain) ;;
fuzz) sh "$here/tools/gx" -o "$tmp/fuzz" "$here/tools/fuzz.gx" ;;
*)
	[ -d "$gen" ] || { echo "falseref: no generator or directory $gen" >&2; exit 2; }
	find "$gen" -maxdepth 1 -name '*_fail.gx' | sort > "$tmp/files"
	n=$(wc -l < "$tmp/files") from=1
	[ "$n" -gt 0 ] || { echo "falseref: no *_fail.gx in $gen" >&2; exit 2; }
	gen=dir
	;;
esac
export FALSEREF_GEN="$gen" FALSEREF_TMP="$tmp"
i=$from
while [ "$i" -lt $((from + n)) ]; do
	echo "$i"
	i=$((i + 1))
done | xargs -P "$(njobs)" -n 1 sh "$0" --one > "$tmp/out" || { echo "falseref: a worker failed" >&2; exit 1; }
sort -n "$tmp/out" > "$tmp/sorted"
[ "$(wc -l < "$tmp/sorted")" -eq "$n" ] || { echo "falseref: $(wc -l < "$tmp/sorted") verdicts for $n programs" >&2; exit 1; }
[ -z "${OUT:-}" ] || cp "$tmp/sorted" "$OUT"

awk -v gen="$1" -v n="$n" -v from="$from" '
{ c[$2]++ }
$2 == "clean" || $2 == "read" || $2 == "stored" || $2 == "other" {
	k = split($3, code, ",")
	for (i = 1; i <= k; i++) {
		seen[code[i]] = 1
		by[code[i], $2]++
		if (k == 1) sole[code[i], $2]++
	}
}
END {
	printf "falseref %s: %d programs, seeds %d..%d\n", gen, n, from, from + n - 1
	printf "  accepted %d, refused for an escape: read %d, stored %d, clean %d; other %d; nomain %d; broken %d; HOLE %d\n",
		c["accepted"], c["read"], c["stored"], c["clean"], c["other"], c["nomain"], c["broken"], c["HOLE"]
	safe = c["accepted"] + c["clean"]
	if (safe) printf "  false refusals: %d of %d programs that run clean or are accepted (%.1f%%)\n", c["clean"], safe, 100 * c["clean"] / safe
	print "  by code (programs naming it; in brackets, naming only it)"
	for (x in seen)
		printf "  %s clean %d (%d) stored %d (%d) read %d (%d) other %d (%d)\n", x,
			by[x, "clean"], sole[x, "clean"], by[x, "stored"], sole[x, "stored"],
			by[x, "read"], sole[x, "read"], by[x, "other"], sole[x, "other"]
}' "$tmp/sorted" > "$tmp/report"
sed -e '/^  E/d' -e '/^  crash/d' "$tmp/report"
grep '^  E\|^  crash' "$tmp/report" | sort || true
if grep -q ' HOLE \| broken ' "$tmp/sorted"; then
	grep ' HOLE \| broken ' "$tmp/sorted"
	exit 1
fi
# a measurement is of nothing if no program ran: n of 10 or more, and none accepted or run clean
if [ "$n" -ge 10 ] && ! grep -q ' accepted\| clean' "$tmp/sorted"; then
	echo "FAIL: falseref: of $n programs none was accepted or ran clean: the generator or gxc broke" >&2
	exit 1
fi
