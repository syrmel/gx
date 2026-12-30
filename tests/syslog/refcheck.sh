#!/bin/sh
# make check-syslog-ref [N=20000]: examples/gsyslog and its two reference
# implementations (tests/syslog/ref/go, tests/syslog/ref/rust: the same core,
# standard library only) must do the same thing, or a comparison of their speed
# compares different programs. For the three:
#   1. a replay (-F) of examples/gsyslog/sample.log, and of N lines made by
#      tests/syslog/gen_lines.py (the corpus mutated every way it knows): the
#      output files are byte for byte the same, and so are the counters;
#   2. tests/syslog/malformed.txt over UDP, over a Unix datagram socket and over
#      TCP (where a message with a line feed in it is two lines): the same;
#   3. limits: -m 100 with a datagram and a TCP line over it: the same counters.
# Needs go and cargo (causes go, cargo), python3 for the generator (cause python3).
set -eu
if [ -z "${SYSLOG_NS:-}" ]; then
	if command -v unshare > /dev/null && command -v ip > /dev/null &&
		unshare -rn sh -c 'ip link set lo up' 2> /dev/null; then
		exec unshare -rn sh tests/netns.sh env SYSLOG_NS=1 sh "$0" "$@"
	fi
fi
n=${N:-20000}
[ "$n" -ge 1 ] || { echo "FAIL: check-syslog-ref: N=$n: nothing to compare" >&2; exit 1; }
command -v go > /dev/null || exec sh tests/skip.sh go "check-syslog-ref needs go"
command -v cargo > /dev/null || exec sh tests/skip.sh cargo "check-syslog-ref needs cargo"
command -v python3 > /dev/null || exec sh tests/skip.sh python3 "check-syslog-ref needs python3 (the line generator)"
export GXC=${GXC:-$(pwd)/gxc}
tmp=$(mktemp -d)
pid=
cleanup() { [ -z "$pid" ] || kill "$pid" 2> /dev/null || true; rm -rf "$tmp"; }
trap cleanup EXIT
trap 'exit 1' INT TERM
fail() { echo "FAIL: check-syslog-ref: $*" >&2; exit 1; }
sh tools/gx -o "$tmp/g" examples/gsyslog/gsyslog.gx 2> /dev/null || fail "gsyslog did not build"
sh tools/gx -o "$tmp/send" tests/syslog/send.gx 2> /dev/null || fail "send did not build"
(cd tests/syslog/ref/go && go build -o "$tmp/go" .) || fail "the Go reference did not build"
(cd tests/syslog/ref/rust && cargo build --release --offline --quiet --target-dir "$tmp/rt" 2> "$tmp/cargo.err") || { cat "$tmp/cargo.err" >&2; fail "the Rust reference did not build"; }
cp "$tmp/rt/release/gsyslogref" "$tmp/rs"
impls="g go rs"

# counters of a run: the last "gsyslog: received=" line
counters() { grep '^gsyslog: received=' "$1" | tail -n 1; }

# same NAME: the outputs ($tmp/NAME.IMPL.out) and counters ($tmp/NAME.IMPL.err) of the three are alike
same() {
	[ -n "$(counters "$tmp/$1.g.err")" ] || fail "$1: gsyslog printed no counters"
	for i in go rs; do
		cmp -s "$tmp/$1.g.out" "$tmp/$1.$i.out" || { diff "$tmp/$1.g.out" "$tmp/$1.$i.out" | head -6 >&2; fail "$1: the output of $i differs from gsyslog's"; }
		[ "$(counters "$tmp/$1.g.err")" = "$(counters "$tmp/$1.$i.err")" ] || fail "$1: the counters of $i differ: $(counters "$tmp/$1.g.err") against $(counters "$tmp/$1.$i.err")"
	done
	[ -s "$tmp/$1.g.out" ] || fail "$1: no output at all"
}

# replay NAME FILE [ARGS]
replay() {
	name=$1 file=$2
	shift 2
	for i in $impls; do
		"$tmp/$i" -o "$tmp/$name.$i.out" -F "$file" -T 2026-11-30T12:00:00Z "$@" 2> "$tmp/$name.$i.err" || fail "$name: $i failed: $(cat "$tmp/$name.$i.err")"
	done
	same "$name"
}
replay sample examples/gsyslog/sample.log
echo "check-syslog-ref: sample.log: the three agree ($(wc -l < "$tmp/sample.g.out") lines)"
python3 -I tests/syslog/gen_lines.py 7 "$n" > "$tmp/fuzz.txt"
replay fuzz "$tmp/fuzz.txt" -q 1000000 -Q 1000000000
echo "check-syslog-ref: $n generated lines: the three agree ($(wc -l < "$tmp/fuzz.g.out") lines, $(counters "$tmp/fuzz.g.err" | sed 's/.*unparsed=\([0-9]*\).*/\1/') unparsed)"

# over the network: NAME TRANSPORT FILE [OPTIONS: one word each, no spaces inside]
net() {
	name=$1 mode=$2 file=$3
	shift 3
	for i in $impls; do
		case $mode in
		udp) listen="-u 0" ;;
		tcp) listen="-t 0" ;;
		unix) listen="-s $tmp/$i.sock" ;;
		esac
		# shellcheck disable=SC2086
		"$tmp/$i" -o "$tmp/$name.$i.out" -T 2026-11-30T12:00:00Z $listen "$@" > /dev/null 2> "$tmp/$name.$i.err" &
		pid=$!
		k=0
		while ! grep -q '^gsyslog: \(udp port\|unix\|tcp port\)' "$tmp/$name.$i.err"; do
			k=$((k + 1))
			[ $k -lt 100 ] || fail "$name: $i did not start"
			sleep 0.05
		done
		case $mode in
		udp) target=$(sed -n 's/^gsyslog: udp port //p' "$tmp/$name.$i.err") ;;
		tcp) target=$(sed -n 's/^gsyslog: tcp port //p' "$tmp/$name.$i.err") ;;
		unix) target=$tmp/$i.sock ;;
		esac
		SEND_PACE=8 "$tmp/send" "$mode" "$target" @"$file" > /dev/null || fail "$name: the sender failed"
		sleep 0.6
		kill -TERM "$pid"
		st=0
		wait "$pid" || st=$?
		pid=
		[ $st = 0 ] || fail "$name: $i ended with status $st: $(tail -n 2 "$tmp/$name.$i.err")"
	done
	same "$name"
}
for mode in udp unix tcp; do
	net "malformed-$mode" $mode tests/syslog/malformed.txt
	echo "check-syslog-ref: malformed.txt over $mode: the three agree ($(wc -l < "$tmp/malformed-$mode.g.out") lines)"
done

# limits: a datagram and a TCP line over -m 100
awk 'BEGIN { for (i = 0; i < 5; i++) printf "<13>Nov  5 23:10:00 h a: short %d\n", i
	printf "<13>Nov  5 23:10:00 h a: "; for (i = 0; i < 150; i++) printf "x"; printf "\n"
	for (i = 5; i < 8; i++) printf "<13>Nov  5 23:10:00 h a: short %d\n", i }' > "$tmp/limits.txt"
net limits-udp udp "$tmp/limits.txt" -m 100
[ "$(counters "$tmp/limits-udp.g.err" | sed 's/.*dropped_toolong=\([0-9]*\).*/\1/')" = 1 ] || fail "limits-udp: the long datagram was not dropped and counted"
net limits-tcp tcp "$tmp/limits.txt" -m 100
[ "$(counters "$tmp/limits-tcp.g.err" | sed 's/.*dropped_toolong=\([0-9]*\).*/\1/')" = 1 ] || fail "limits-tcp: the long line was not dropped and counted"
# the connection goes on after the long line: the 3 short lines that follow it arrived too
for i in $impls; do
	[ "$(wc -l < "$tmp/limits-tcp.$i.out")" = 8 ] || fail "limits-tcp: $i wrote $(wc -l < "$tmp/limits-tcp.$i.out") lines, wanted 8 (the lines after the long one are lost)"
done
echo "check-syslog-ref: -m 100: the three agree (a long datagram, a long TCP line, the connection goes on after it)"

# a replay: a line of exactly -m bytes passes; one over it ends the replay, which says so and
# exits 1 (nothing in a replay is dropped without a word)
awk 'BEGIN { printf "<13>Nov  5 23:10:00 h a: "; for (i = 0; i < 75; i++) printf "x"; printf "\n" }' > "$tmp/exact.txt"
[ "$(wc -c < "$tmp/exact.txt")" = 101 ] || fail "replay limits: the test line is not 100 bytes and a newline"
replay exact "$tmp/exact.txt" -m 100
[ "$(counters "$tmp/exact.g.err" | sed 's/^gsyslog: received=\([0-9]*\) .*/\1/')" = 1 ] || fail "replay exact: a line of exactly -m bytes was not taken"
for i in $impls; do
	st=0
	"$tmp/$i" -o "$tmp/over.$i.out" -F "$tmp/limits.txt" -T 2026-11-30T12:00:00Z -m 100 2> "$tmp/over.$i.err" || st=$?
	[ $st = 1 ] || fail "replay over -m: $i ended with status $st, wanted 1"
	grep -q 'raise -m' "$tmp/over.$i.err" || fail "replay over -m: $i did not say that -m stopped it: $(cat "$tmp/over.$i.err")"
done
same over
[ "$(counters "$tmp/over.g.err" | sed 's/^gsyslog: received=\([0-9]*\) .*/\1/')" = 5 ] || fail "replay over -m: not the 5 lines before the long one"
echo "check-syslog-ref: -F -m 100: a line of 100 passes, one over ends the replay with status 1 (the three agree)"
