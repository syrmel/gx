#!/bin/sh
# usage: tests/breakchecks.sh [--slow]   (make check-checks, part of make test;
# --slow: make check-checks-slow, the cases that take seconds or need go, run
# by the nightly)
# The checks, broken on purpose: each is given nothing to look at (an empty
# input, a gxc that refuses everything, a disabled detector) and must fail,
# saying so. A new check that can find nothing to look at gets a case here.
# Honours GXC. Cases needing clang or python3 say SKIPPED without.
set -u
unset SKIPLOG # a case that calls skip.sh must not write to the caller's log (the nightly's summary)
real=${GXC:-$(pwd)/gxc}
case $real in /*) ;; *) real=$(pwd)/$real ;; esac
[ -x "$real" ] || { echo "FAIL: breakchecks: no gxc at $real" >&2; exit 1; }
tmp=$(mktemp -d) && [ -d "$tmp" ] || { echo "breakchecks: mktemp failed" >&2; exit 1; }
trap 'rm -rf "$tmp"' EXIT
mkdir "$tmp/empty"
cases=0 bad=0

# fake NAME: a gxc made of the shell script on stdin; "real" is the one under test
fake() {
	{ printf '#!/bin/sh\nreal="%s"\n' "$real"; cat; } > "$tmp/$1"
	chmod +x "$tmp/$1"
}

# broken NAME MESSAGE CMD...: CMD must fail, and print MESSAGE
broken() {
	name=$1 msg=$2
	shift 2
	cases=$((cases + 1))
	if "$@" > "$tmp/log" 2>&1; then
		echo "FAIL: breakchecks: $name: passed"
		bad=$((bad + 1))
	elif ! grep -q -F -- "$msg" "$tmp/log"; then
		echo "FAIL: breakchecks: $name: failed, but not with \"$msg\":"
		tail -n 5 "$tmp/log"
		bad=$((bad + 1))
	fi
}

fake refuse <<'F'
echo "p.gx:1:1: error: refused" >&2
exit 1
F
# builds the generator, refuses every program it generates
fake refusegen <<'F'
for a; do
	case $a in p.gx | */p.gx) echo "$a:1:1: error: refused" >&2; exit 1 ;; esac
done
exec "$real" "$@"
F
# any program becomes one with no task
fake notasks <<'F'
echo '/* gx-link: */'
F
# C no compiler takes (analyze.sh calls: -o OUT SRC)
fake badc <<'F'
echo 'int main( {' > "$2"
F
# refuses constfuzz's generated functions, accepts the program without them
fake nofns <<'F'
for f; do :; done
errs=$(awk '/^fn .*q \[\]In, r \[\]\[\]int/ { print FILENAME ":" NR ":1: error: refused" }' "$f")
[ -z "$errs" ] || { echo "$errs" >&2; exit 1; }
exec "$real" "$@"
F
# the switches of the marks have no effect
fake noswitch <<'F'
unset GXC_MUTATE_MARKS
exec "$real" "$@"
F
# a gxc whose escape switch does nothing: every escape-refused case stays refused
fake noescapeoff <<'F'
unset GXC_MUTATE
exec "$real" "$@"
F
# a gxc that dies by a signal
fake crash <<'F'
kill -SEGV $$
F
# the C of every program loses its GX_STATS memory line
fake nostats <<'F'
out= prev=
for a; do [ "$prev" = -o ] && out=$a; prev=$a; done
if [ -n "$out" ]; then
	"$real" "$@" || exit $?
	sed -i 's/gx: memory: peak/gx: memory: PEAK/' "$out"
else
	t=$(mktemp) || exit 1
	"$real" "$@" > "$t" || { rm -f "$t"; exit 1; }
	sed 's/gx: memory: peak/gx: memory: PEAK/' "$t"
	rm -f "$t"
fi
F

if [ "${1:-}" = --slow ]; then
	if command -v python3 > /dev/null; then
		broken "hostile, no connection made" "connections were made" \
			env HOSTILE_N=0 GXC="$real" sh tests/hostile.sh
		printf '#!/bin/sh\necho garbage\n' > "$tmp/badcron"
		chmod +x "$tmp/badcron"
		broken "latency, a gcron that prints garbage" "gcron: 0 samples" \
			env LATENCY_GCRON="$tmp/badcron" GXC="$real" python3 -I tests/latency.py -n 3
		broken "markdown, no mutant" "no mutant was run" \
			env GXC="$real" N=0 sh tests/markdown.sh
		mkdir "$tmp/pyempty"
		printf '#!/bin/sh\nfor a; do last=$a; done\n: > "$last"\n' > "$tmp/pyempty/python3"
		chmod +x "$tmp/pyempty/python3"
		broken "tinyexpr, a generator that writes no expression" "no expressions" \
			env PATH="$tmp/pyempty:$PATH" GXC="$real" sh tests/corpus/tinyexpr.sh
	else
		sh tests/skip.sh python3 "slow breakchecks of hostile, latency, markdown and the corpus need python3" || bad=$((bad + 1))
	fi
	if command -v go > /dev/null && command -v curl > /dev/null; then
		broken "chat, no traffic" "the numbers above are empty" \
			env GXC="$real" CONNS=20 SECS=0 THREADS=2 sh tests/chat.sh
	else
		sh tests/skip.sh go "slow breakchecks of chat need go and curl" || bad=$((bad + 1))
	fi
	if command -v valgrind > /dev/null; then
		{ cat tests/irbench.tsv; printf 'g/nosuchbench\t100\n'; } > "$tmp/ir.extra"
		awk -F'\t' '$1 == "g/trees" { $2 = $2 * 100 } { print $1 "\t" $2 }' tests/irbench.tsv > "$tmp/ir.fell"
		broken "irbench, a saved row that was not measured" "was not measured" \
			env GXC="$real" IRBASE="$tmp/ir.extra" sh tests/irbench.sh
		broken "irbench, a fall to a hundredth" "ran nothing" \
			env GXC="$real" IRBASE="$tmp/ir.fell" sh tests/irbench.sh
	else
		sh tests/skip.sh valgrind "slow breakchecks of irbench need valgrind" || bad=$((bad + 1))
	fi
	# the syslog and udp checks trust tests/syslog/send.gx and tests/udp/v6.gx
	if sh tools/gx -o "$tmp/send" tests/syslog/send.gx > /dev/null 2>&1; then
		broken "send, a collector that is not there" "were sent" "$tmp/send" udp 1 200 100
	else
		echo "FAIL: breakchecks: send.gx did not build"
		bad=$((bad + 1))
	fi
	# a sender that reports success for half of what it was asked: nothing is lost on
	# unix and tcp, so the bench must see all N arrive
	fake halfsend <<'F'
n=$#
while [ "$n" -gt 0 ]; do
	a=$1
	shift
	case $a in
	*/syslog/send.gx)
		d=$(mktemp -d)
		sed 's|n = int(args\[3\].parse_int() or { 0 })|& / 2|' "$a" > "$d/send.gx"
		a=$d/send.gx ;;
	esac
	set -- "$@" "$a"
	n=$((n - 1))
done
exec "$real" "$@"
F
	broken "syslog bench, a sender that sends half" "nothing is lost on this transport" \
		env GXC="$tmp/halfsend" N=1000 SIZES=100 MODES=unix sh tests/syslogbench.sh
	# a host with ::1 must run check-udp's IPv6 leg: a program that says "no ipv6" (as
	# one did for any send_to error) is a failure there, not a skip
	if grep -q '^00000000000000000000000000000001 ' /proc/net/if_inet6 2> /dev/null; then
		printf 'fn main() {\n\tprintln("no ipv6")\n}\n' > "$tmp/nov6.gx"
		fake nov6 <<'F'
n=$#
while [ "$n" -gt 0 ]; do
	a=$1
	shift
	case $a in */udp/v6.gx) a=$NOV6 ;; esac
	set -- "$@" "$a"
	n=$((n - 1))
done
exec "$real" "$@"
F
		broken "udp, an IPv6 test that fails where ::1 exists" "IPv6 echo is not what it should be" \
			env NOV6="$tmp/nov6.gx" GXC="$tmp/nov6" N=2000 sh tests/udp.sh
	else
		sh tests/skip.sh ipv6 "slow breakchecks of check-udp's IPv6 leg need a ::1" || bad=$((bad + 1))
	fi
	echo "breakchecks (slow): $cases cases, $bad failed"
	[ "$cases" -gt 0 ] && [ "$bad" = 0 ]
	exit
fi

broken "fanout, a DELAY without a unit" "is not a number with a unit" \
	env GXC="$real" DELAY=5 sh tests/fanout.sh
broken "netns, no command" "no command given" sh tests/netns.sh
broken "net valgrind, no such test" "no such test" env GXC="$real" TESTS=nosuch sh tests/netvalgrind.sh
broken "udp, N=0" "nothing to send" env GXC="$real" N=0 sh tests/udp.sh
broken "syslog quick, N=0" "nothing to send" env GXC="$real" N=0 sh tests/syslogquick.sh
broken "syslog, N=0" "nothing to send" env GXC="$real" N=0 sh tests/syslog.sh
broken "syslog bench, N=0" "too few messages" env GXC="$real" N=0 sh tests/syslogbench.sh
broken "syslog ref, N=0" "nothing to compare" env GXC="$real" N=0 sh tests/syslog/refcheck.sh
broken "syslog compare, N=0" "too few messages" env GXC="$real" N=0 sh tests/syslogcompare.sh
broken "syslog compare, no such collector" "no collector called" env GXC="$real" COLLECTORS=nosuch sh tests/syslogcompare.sh
# regress.sh: an empty file would shift NEW and OLD; no G row compared nothing
: > "$tmp/empty.tsv"
printf 'x\tC\t10\nx\tG\t12\n' > "$tmp/ok.tsv"
printf 'x\tC\t10\n' > "$tmp/noG.tsv"
broken "regress, an empty NEW" "is empty" sh tests/regress.sh "$tmp/empty.tsv" "$tmp/ok.tsv"
broken "regress, an empty OLD" "is empty" sh tests/regress.sh "$tmp/ok.tsv" "$tmp/empty.tsv"
broken "regress, a NEW with no G row" "nothing was compared" sh tests/regress.sh "$tmp/noG.tsv" "$tmp/ok.tsv"

# gate.sh: a row slow twice fails; a rerun without the row is not a pass
printf 'nl x\tC\t10\nnl x\tG\t30\n' > "$tmp/slow.tsv"
printf 'nl x\tC\t10\nnl x\tG\t12\n' > "$tmp/base.tsv"
broken "gate, slow twice" "slow twice" \
	env RERUN_DELAY=0 RERUN_CMD="cp $tmp/slow.tsv \$SAVE" sh tests/gate.sh "$tmp/slow.tsv" "$tmp/base.tsv"
broken "gate, a rerun without the row" "lacks a failed row" \
	env RERUN_DELAY=0 RERUN_CMD="cp $tmp/noG.tsv \$SAVE" sh tests/gate.sh "$tmp/slow.tsv" "$tmp/base.tsv"

broken "e2e, an empty directory" "no program ran" \
	env GXC="$real" E2E_DIR="$tmp/empty" sh tests/e2e.sh
broken "sched, programs that don't build" "doesn't build" \
	env GXC="$tmp/refuse" SEEDS=1 sh tests/sched.sh
broken "sched, no program with tasks" "no program with tasks ran" \
	env GXC="$tmp/notasks" SEEDS=1 sh tests/sched.sh
if [ "$(uname)" = Darwin ]; then
	sh tests/skip.sh linux "breakchecks of faults need Linux: tests/faults/shim.c" || bad=$((bad + 1))
else
	broken "faults, no fault injected" "no fault was injected" \
		env GXC="$real" sh tests/faults.sh no_such_program
fi
mkdir "$tmp/known"
cp tests/run/hello.gx tests/run/hello.out "$tmp/known/"
printf 'hello\tlisted, though it passes\n' > "$tmp/known.list"
broken "e2e, a program listed as failing that passes" "passes, but is listed" \
	env GXC="$real" E2E_DIR="$tmp/known" E2E_KNOWN="$tmp/known.list" sh tests/e2e.sh
broken "edgefuzz, a file that isn't there" "no file" \
	env GXC="$real" sh tests/edgefuzz.sh "$tmp/no_such_program.gx"
broken "edgefuzz, no usable program" "no program was usable" \
	env GXC="$tmp/refuse" sh tests/edgefuzz.sh tests/run/hello.gx
broken "edgefuzz, no site to mutate" "no probe ran" \
	env GXC="$real" sh tests/edgefuzz.sh tests/run/hello.gx
broken "edgefuzz, gxc dies" "gxc died" \
	env GXC="$tmp/crash" sh tests/edgefuzz.sh tests/run/hello.gx
broken "core_g, a refusal that stays unjudged" "refused, and tests/core_g.expected says" \
	env GXC="$tmp/noescapeoff" sh tests/core_g.sh
if command -v python3 > /dev/null; then
	broken "core diff, no program" "no program was compared" \
		python3 -I tests/core/diff.py --gxc "$real" --n 0
fi
broken "difffuzz, no programs" "no programs asked for" \
	env GXC="$real" N=0 sh tests/difffuzz.sh

# the skip policy (tests/skip.sh): a skip that isn't allowed fails
mkdir "$tmp/shim"
cat > "$tmp/shim/curl-junk" <<'S'
#!/bin/sh
while [ $# -gt 0 ]; do
	[ "$1" = -o ] && { shift; echo junk > "$1"; exit 0; }
	shift
done
exit 1
S
cat > "$tmp/shim/curl-down" <<'S'
#!/bin/sh
exit 6
S
chmod +x "$tmp/shim/curl-junk" "$tmp/shim/curl-down"
mkdir "$tmp/junkbin" "$tmp/downbin"
ln -s "$tmp/shim/curl-junk" "$tmp/junkbin/curl"
ln -s "$tmp/shim/curl-down" "$tmp/downbin/curl"
printf 'f\tinih\towner/repo\t0000\tfile.c\tfile.c\t%s\t1\tMIT\n' 0000000000000000000000000000000000000000000000000000000000000000 > "$tmp/SOURCES"
broken "skip.sh, a cause not allowed" "skipped, and not allowed (clang)" \
	env ALLOW_SKIP= sh tests/skip.sh clang "x needs clang"
broken "skip.sh, another cause allowed" "skipped, and not allowed (clang)" \
	env ALLOW_SKIP=go,python3 sh tests/skip.sh clang "x needs clang"
cases=$((cases + 1))
if ! ALLOW_SKIP="go clang" sh tests/skip.sh clang "x needs clang" > "$tmp/log" 2>&1 || ! grep -q "^SKIPPED (clang): x needs clang" "$tmp/log"; then
	echo "FAIL: breakchecks: skip.sh, an allowed skip: not printed or not 0"
	bad=$((bad + 1))
fi
broken "analyze, the tool is missing" "skipped, and not allowed (nosuchcc)" \
	env ANALYZER=nosuchcc sh tests/analyze.sh
broken "regex, no oracle libc" "skipped, and not allowed (glibc)" \
	env CC=false ALLOW_SKIP= sh tests/regex.sh
broken "corpus, the network is down" "skipped, and not allowed (network)" \
	env PATH="$tmp/downbin:$PATH" SOURCES="$tmp/SOURCES" CORPUS_DIR="$tmp/nosrc" ALLOW_SKIP= sh tests/corpus/inih.sh
broken "corpus, a pinned file that changed is no skip" "the pinned file has changed" \
	env PATH="$tmp/junkbin:$PATH" SOURCES="$tmp/SOURCES" CORPUS_DIR="$tmp/nosrc2" ALLOW_SKIP=all sh tests/corpus/inih.sh
# library and fuzz checks (Batch 3 of the audit)
mkdir "$tmp/nolimit" "$tmp/gzbin" "$tmp/pybad"
printf '#!/bin/sh\nshift\nunset GX_MAX_MEMORY\nexec "$@"\n' > "$tmp/nolimit/timeout"
realgzip=$(command -v gzip)
# the oracle of check-gzip is GNU gzip: BusyBox accepts some damaged files (gzip 1.15 no longer
# says "GNU gzip" in --version, but still names the FSF; BusyBox does neither)
[ -z "$realgzip" ] || "$realgzip" --version 2>&1 | grep -q "GNU gzip\|Free Software Foundation" || realgzip=
printf '#!/bin/sh\ncase "$*" in *o.gz*) %s "$@"; exit 3 ;; esac\nexec %s "$@"\n' "$realgzip" "$realgzip" > "$tmp/gzbin/gzip"
printf '#!/bin/sh\nexit 1\n' > "$tmp/pybad/python3"
chmod +x "$tmp/nolimit/timeout" "$tmp/gzbin/gzip" "$tmp/pybad/python3"
broken "maphash, no stats line" "no GX_STATS line" \
	env GXC="$tmp/nostats" sh tests/maphash.sh
if command -v python3 > /dev/null; then
	broken "growfuzz, the memory limit never fires" "none of 10 programs grew" \
		env PATH="$tmp/nolimit:$PATH" GXC="$real" N=10 sh tests/growfuzz.sh
	broken "csv, no stats line" "no GX_STATS memory line" \
		env GXC="$tmp/nostats" N=10 sh tests/csv.sh
	broken "csv, N=0" "nothing to compare" env GXC="$real" N=0 sh tests/csv.sh
	broken "decimal, N=0" "nothing to compare" env GXC="$real" N=0 sh tests/decimal.sh
	broken "regex, N=0" "nothing to compare" env GXC="$real" N=0 sh tests/regex.sh
fi
if [ -n "$realgzip" ]; then
	broken "gzip, a decompressor that refuses what it wrote" "refuses G's" \
		env PATH="$tmp/gzbin:$PATH" GXC="$real" sh tests/gzip.sh
else
	sh tests/skip.sh gzip "the gzip case needs GNU gzip (BusyBox's accepts damaged files)" || bad=$((bad + 1))
fi
if command -v clang > /dev/null && command -v python3 > /dev/null; then
	broken "crashfuzz, the generator fails" "the generator failed" \
		env PATH="$tmp/pybad:$PATH" N=2 sh tests/crashfuzz.sh
fi
if command -v clang > /dev/null; then
	broken "libfuzz, no such target" "no target named nosuch" \
		env T=nosuch sh tests/libfuzz.sh
fi

broken "provrace, built without -P" "built without -P" \
	env GXC="$real" GXCFLAGS= sh tests/provrace.sh

if command -v clang > /dev/null; then
	broken "analyze, no program" "no program to analyze" \
		env GXC="$real" PROGS= sh tests/analyze.sh
	broken "analyze, C that doesn't compile" "analyzer failed" \
		env GXC="$tmp/badc" PROGS=tests/run/hello.gx sh tests/analyze.sh
else
	sh tests/skip.sh clang "breakchecks of analyze need clang" || bad=$((bad + 1))
fi

if command -v python3 > /dev/null; then
	broken "constfuzz, no function kept" "gxc kept only 0 functions" \
		env GXC="$tmp/nofns" python3 -I tests/constfuzz.py -n 2
	broken "constfuzz, a switch that does nothing" "NOT CAUGHT" \
		env GXC="$tmp/noswitch" python3 -I tests/constfuzz.py -n 10 --mutant view
	broken "difffuzz, every program refused" "only 0 of 50 programs compared" \
		env GXC="$tmp/refusegen" GEN=lang N=50 sh tests/difffuzz.sh
	if command -v clang > /dev/null; then
		broken "fuzz, every program refused" "only 0 of 50 programs accepted" \
			env GXC="$tmp/refusegen" N=50 sh tests/fuzz.sh
		broken "fuzz, a short run, every program refused" "only 0 of 10 programs accepted" \
			env GXC="$tmp/refusegen" N=10 sh tests/fuzz.sh
		broken "falseref, no program accepted or clean" "none was accepted or ran clean" \
			env GXC="$tmp/refusegen" sh tests/falseref.sh frgen 10
	else
		sh tests/skip.sh clang "breakchecks of fuzz and falseref need clang" || bad=$((bad + 1))
	fi
else
	sh tests/skip.sh python3 "breakchecks of constfuzz, difffuzz and fuzz need python3" || bad=$((bad + 1))
fi

echo "breakchecks: $cases cases, $bad failed"
[ "$cases" -gt 0 ] && [ "$bad" = 0 ]
