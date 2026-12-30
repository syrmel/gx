#!/bin/sh
# make check-syslog-bench [N=1000000] [SIZES="100 1000 8000"] [MODES="udp unix tcp"]
# [BYTES=100000000]: examples/gsyslog fed by a G sender over each transport,
# unpaced, in a network namespace of its own. Per transport and message size
# (N messages of SIZE bytes, at most BYTES of them): messages and MB a second
# from the first send until the collector is idle (its CPU time stops
# changing), what the collector wrote, what it dropped, what the kernel lost
# before the collector read it (UDP only: Unix datagrams and TCP make the
# sender wait), the collector's resident memory a tenth of the way and at the
# end, and its peak. Once more at 100 bytes with the sink /dev/null, to show
# what the disk costs.
# A measurement, not a verdict: it fails on what would make the numbers empty
# (a collector that dies, nothing written, counters that don't add up) and on
# one thing that is a verdict, memory: resident memory growing by more than
# 4 MB between a tenth of the way and the end.
# The incumbents the roadmap names (rsyslog, syslog-ng, Fluent Bit) are not run.
set -eu
if [ -z "${SYSLOG_NS:-}" ]; then
	if command -v unshare > /dev/null && command -v ip > /dev/null &&
		unshare -rn sh -c 'ip link set lo up' 2> /dev/null; then
		exec unshare -rn sh tests/netns.sh env SYSLOG_NS=1 sh "$0" "$@"
	fi
fi
n=${N:-1000000}
sizes=${SIZES:-"100 1000 8000"}
modes=${MODES:-"udp unix tcp"}
bytes=${BYTES:-100000000}
[ "$n" -ge 10 ] || { echo "FAIL: check-syslog-bench: N=$n: too few messages to measure" >&2; exit 1; }
export GXC=${GXC:-$(pwd)/gxc}
tmp=$(mktemp -d)
pid=
cleanup() { [ -z "$pid" ] || kill "$pid" 2> /dev/null || true; rm -rf "$tmp"; }
trap cleanup EXIT
trap 'exit 1' INT TERM
fail() { echo "FAIL: check-syslog-bench: $*" >&2; exit 1; }
sh tools/gx -o "$tmp/gsyslog" examples/gsyslog/gsyslog.gx 2> /dev/null || fail "gsyslog did not build"
sh tools/gx -o "$tmp/send" tests/syslog/send.gx 2> /dev/null || fail "send did not build"

cs() { awk '{ printf "%d", $1 * 100 }' /proc/uptime; } # centiseconds since boot
vm() { awk -v k="$2" '$1 == k ":" { print $2 }' "/proc/$1/status"; }
ticks() { awk '{ print $14 + $15 }' "/proc/$1/stat"; } # the collector's CPU time, in ticks
val() { printf '%s\n' "$last" | tr ' ' '\n' | sed -n "s/^$1=//p"; }

printf '%-5s %6s %9s %9s %7s %9s %9s %9s %8s %16s %8s %s\n' mode size sent msgs/s MB/s written dropped lost_k sink rss_KB_10%-end peak_KB
run() { # MODE SIZE COUNT SINK
	mode=$1 size=$2 count=$3 sink=$4
	out=$tmp/out.log
	[ "$sink" = null ] && out=/dev/null
	rm -f "$tmp/gsyslog.err" "$tmp/sock"
	[ "$sink" = null ] || rm -f "$out"
	case $mode in
	udp) "$tmp/gsyslog" -o "$out" -u 0 -m 65535 -T T > /dev/null 2> "$tmp/gsyslog.err" & ;;
	unix) "$tmp/gsyslog" -o "$out" -s "$tmp/sock" -m 65535 -T T > /dev/null 2> "$tmp/gsyslog.err" & ;;
	tcp) "$tmp/gsyslog" -o "$out" -t 0 -m 65535 -T T > /dev/null 2> "$tmp/gsyslog.err" & ;;
	esac
	pid=$!
	i=0
	while ! grep -q '^gsyslog: \(udp port\|unix\|tcp port\)' "$tmp/gsyslog.err"; do
		i=$((i + 1))
		[ $i -lt 100 ] || { cat "$tmp/gsyslog.err" >&2; fail "the collector did not start"; }
		sleep 0.05
	done
	case $mode in
	udp) target=$(sed -n 's/^gsyslog: udp port //p' "$tmp/gsyslog.err") ;;
	unix) target=$tmp/sock ;;
	tcp) target=$(sed -n 's/^gsyslog: tcp port //p' "$tmp/gsyslog.err") ;;
	esac
	first=$((count / 10))
	t0=$(cs)
	SEND_PACE=0 "$tmp/send" "$mode" "$target" "$first" "$size" b > /dev/null || fail "the sender failed"
	# idle: the collector's CPU time has stopped changing
	idle() {
		prev=-1 stable=0 lastchange=$(cs)
		while [ $stable -lt 6 ]; do
			sleep 0.05
			kill -0 "$pid" 2> /dev/null || fail "the collector died"
			t=$(ticks "$pid")
			if [ "$t" = "$prev" ]; then stable=$((stable + 1)); else stable=0 prev=$t lastchange=$(cs); fi
		done
	}
	idle
	rss1=$(vm "$pid" VmRSS)
	SEND_PACE=0 "$tmp/send" "$mode" "$target" $((count - first)) "$size" b > /dev/null || fail "the sender failed"
	idle
	end=$lastchange
	rss2=$(vm "$pid" VmRSS)
	peak=$(vm "$pid" VmHWM)
	kill -TERM "$pid"
	st=0
	wait "$pid" || st=$?
	pid=
	[ $st = 0 ] || { cat "$tmp/gsyslog.err" >&2; fail "the collector ended with status $st"; }
	last=$(grep '^gsyslog: received=' "$tmp/gsyslog.err" | tail -n 1)
	[ -n "$last" ] || fail "the collector printed no counters"
	recv=$(val received) written=$(val written)
	dropped=$(($(val dropped_queue) + $(val dropped_sink) + $(val dropped_toolong) + $(val dropped_shutdown)))
	sum=$(($(val filtered) + written + dropped))
	[ "$recv" = "$sum" ] || fail "$mode $size: received=$recv but the rest add up to $sum ($last)"
	[ "$written" -gt 0 ] || fail "$mode $size: nothing written ($last)"
	# Unix datagrams and TCP make the sender wait: the collector gets all of them
	case $mode in
	unix | tcp) [ "$recv" = "$count" ] || fail "$mode $size: $count sent, the collector received $recv: nothing is lost on this transport" ;;
	esac
	[ $((rss2 - rss1)) -le 4096 ] || fail "$mode $size: resident memory grew from $rss1 to $rss2 KB"
	el=$((end - t0))
	[ $el -gt 0 ] || el=1
	awk -v m="$mode" -v sz="$size" -v c="$count" -v w="$written" -v d="$dropped" -v r="$recv" -v el="$el" -v sk="$sink" -v r1="$rss1" -v r2="$rss2" -v pk="$peak" \
		'BEGIN { s = el / 100; printf "%-5s %6d %9d %9d %7.1f %9d %9d %9d %8s %7d ->%7d %8d\n", m, sz, c, w / s, w * sz / s / 1048576, w, d, c - r, sk, r1, r2, pk }'
}

for size in $sizes; do
	count=$n
	[ $((count * size)) -le "$bytes" ] || count=$((bytes / size))
	[ "$count" -ge 10 ] || count=10
	for mode in $modes; do
		run "$mode" "$size" "$count" file
	done
done
for mode in $modes; do
	run "$mode" 100 "$n" null
done
