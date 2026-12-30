#!/bin/sh
# make check-syslog-compare [N=500000] [SIZES="100 1000"] [MODES="udp unix tcp"]
# [GSYSLOG_OPTS="-b 262144"] [BYTES=50000000] [COLLECTORS="gsyslog rsyslogd syslog-ng vector otelcol"] [FETCH=1]:
# examples/gsyslog against rsyslog and syslog-ng (both C), Vector (Rust) and the
# OpenTelemetry Collector (Go), the same G sender, the same messages, the same
# sink (a file), in a network namespace of its own. Vector and otelcol are used
# if installed or already in the cache of tests/syslog/fetch.sh; FETCH=1
# downloads them (about 170 MB, pinned and checked by SHA-256). Vector has no
# Unix datagram source and the Collector's syslog receiver takes UDP and TCP
# only: those rows are "n/a". The Collector's receiver reads one RFC at a time
# (5424 here, so its messages are all 5424), and its file exporter writes JSON,
# one object a batch, so its lines are not messages.
#  1. Throughput: per collector, transport and message size, messages a second
#     from the first send until the collector is idle (its CPU time stops
#     changing), lines in the file, what was lost, CPU time a message, peak
#     resident memory, and its growth between a tenth of the way and the end.
#  2. Malformed input (tests/syslog/malformed.txt: bad priorities, a NUL,
#     escape sequences, a forged line, fields over their limits, structured
#     data left open, a message of 4 KB) over UDP, then one plain message: did
#     the collector survive and go on (the canary), how many lines each message
#     became, whether a message made a line of its own (FORGED-*), and how many
#     output lines hold a raw control byte.
# Each collector is configured with its defaults for what matters here (queues,
# batch sizes) and one source, one file destination; the configurations are
# printed. A measurement, not a verdict: it fails when a collector dies, writes
# nothing or can't be started. rsyslog and syslog-ng are skipped (cause rsyslog,
# syslog-ng: fails unless allowed) where they are not installed.
set -eu
# FETCH=1 downloads here, outside the namespace (which has no network)
if [ -z "${SYSLOG_NS:-}" ] && [ "${FETCH:-0}" = 1 ]; then
	for c in ${COLLECTORS:-vector otelcol}; do
		case $c in vector | otelcol)
			command -v "$c" > /dev/null 2>&1 || {
				st=0
				sh tests/syslog/fetch.sh "$c" > /dev/null || st=$?
				[ "$st" != 1 ] || { echo "FAIL: check-syslog-compare: $c: the download did not check out" >&2; exit 1; }
			} ;;
		esac
	done
fi
if [ -z "${SYSLOG_NS:-}" ]; then
	if command -v unshare > /dev/null && command -v ip > /dev/null &&
		unshare -rn sh -c 'ip link set lo up' 2> /dev/null; then
		exec unshare -rn sh tests/netns.sh env SYSLOG_NS=1 sh "$0" "$@"
	fi
fi
n=${N:-500000}
sizes=${SIZES:-"100 1000"}
modes=${MODES:-"udp unix tcp"}
bytes=${BYTES:-50000000}
collectors=${COLLECTORS:-"gsyslog rsyslogd syslog-ng vector otelcol"}
# also: gsyslog1, gsyslog-go, gsyslog-go1, gsyslog-rs, gsyslog-rs1 (the references of
# tests/syslog/ref; a name ending in 1 runs on one core: taskset -c 0, and GOMAXPROCS=1 for Go)
[ "$n" -ge 10 ] || { echo "FAIL: check-syslog-compare: N=$n: too few messages to measure" >&2; exit 1; }
export GXC=${GXC:-$(pwd)/gxc}
tmp=$(mktemp -d)
pid=
cleanup() { [ -z "$pid" ] || kill "$pid" 2> /dev/null || true; rm -rf "$tmp"; }
trap cleanup EXIT
trap 'exit 1' INT TERM
fail() { echo "FAIL: check-syslog-compare: $*" >&2; exit 1; }
sh tools/gx -o "$tmp/gsyslog" examples/gsyslog/gsyslog.gx 2> /dev/null || fail "gsyslog did not build"
sh tools/gx -o "$tmp/send" tests/syslog/send.gx 2> /dev/null || fail "send did not build"

have=
for c in $collectors; do
	case $c in
	gsyslog | gsyslog1) have="$have $c" ;;
	gsyslog-go | gsyslog-go1)
		command -v go > /dev/null || { sh tests/skip.sh go "check-syslog-compare: $c needs go" || exit 1; continue; }
		[ -x "$tmp/gs-go" ] || (cd tests/syslog/ref/go && go build -o "$tmp/gs-go" .) || fail "the Go reference did not build"
		have="$have $c" ;;
	gsyslog-rs | gsyslog-rs1)
		command -v cargo > /dev/null || { sh tests/skip.sh cargo "check-syslog-compare: $c needs cargo" || exit 1; continue; }
		if [ ! -x "$tmp/gs-rs" ]; then
			(cd tests/syslog/ref/rust && cargo build --release --offline --quiet --target-dir "$tmp/rt" 2> "$tmp/cargo.err") || { cat "$tmp/cargo.err" >&2; fail "the Rust reference did not build"; }
			cp "$tmp/rt/release/gsyslogref" "$tmp/gs-rs"
		fi
		have="$have $c" ;;
	rsyslogd) if command -v rsyslogd > /dev/null; then have="$have rsyslogd"; else sh tests/skip.sh rsyslog "check-syslog-compare: rsyslogd is not installed" || exit 1; fi ;;
	syslog-ng) if command -v syslog-ng > /dev/null; then have="$have syslog-ng"; else sh tests/skip.sh syslog-ng "check-syslog-compare: syslog-ng is not installed" || exit 1; fi ;;
	vector | otelcol)
		bin=$(command -v "$c" 2> /dev/null || true)
		[ -n "$bin" ] || { st=0; if [ "${FETCH:-0}" = 1 ]; then bin=$(sh tests/syslog/fetch.sh "$c") || st=$?; else bin=$(sh tests/syslog/fetch.sh "$c" --cached) || st=$?; fi; }
		if [ -n "$bin" ] && [ -x "$bin" ]; then
			eval "bin_$c=$bin"
			have="$have $c"
		elif [ "${st:-0}" = 1 ]; then
			fail "$c: the download did not check out"
		else
			sh tests/skip.sh "$c" "check-syslog-compare: $c is not installed or cached (FETCH=1 downloads it)" || exit 1
		fi ;;
	*) fail "COLLECTORS: no collector called $c" ;;
	esac
done
[ -n "$have" ] || { echo "check-syslog-compare: no collector to run"; exit 0; }
for c in $have; do
	case $c in
	rsyslogd) echo "rsyslog: $(rsyslogd -v 2>&1 | sed -n 1p | cut -c1-60)" ;;
	syslog-ng) echo "syslog-ng: $(syslog-ng -V 2>&1 | sed -n 1p)" ;;
	vector) eval "echo \"vector: \$($bin_vector --version | sed -n 1p | cut -c1-40)\"" ;;
	otelcol) eval "echo \"otelcol: \$($bin_otelcol --version | sed -n 1p)\"" ;;
	gsyslog | gsyslog1) echo "$c: $(git rev-parse --short HEAD 2> /dev/null || echo "this tree")" ;;
	gsyslog-go | gsyslog-go1) echo "$c: tests/syslog/ref/go, $(go version | cut -d' ' -f3)" ;;
	gsyslog-rs | gsyslog-rs1) echo "$c: tests/syslog/ref/rust, $(rustc --version | cut -d' ' -f1-2)" ;;
	esac
done

cs() { awk '{ printf "%d", $1 * 100 }' /proc/uptime; }
vm() { awk -v k="$2" '$1 == k ":" { print $2 }' "/proc/$1/status"; }
ticks() { awk '{ print $14 + $15 }' "/proc/$1/stat"; }
CPT=$(getconf CLK_TCK)

# config COLLECTOR MODE OUT: writes the configuration, sets $target (a port or a path)
config() {
	coll=$1 mode=$2 out=$3
	case $mode in
	udp | tcp) target=15140 ;;
	unix) target=$tmp/sock ;;
	esac
	case $coll in
	rsyslogd)
		{
			echo "global(workDirectory=\"$tmp\")"
			case $mode in
			udp) echo 'module(load="imudp")'; echo "input(type=\"imudp\" port=\"$target\" address=\"127.0.0.1\")" ;;
			tcp) echo 'module(load="imtcp")'; echo "input(type=\"imtcp\" port=\"$target\" address=\"127.0.0.1\")" ;;
			unix) echo 'module(load="imuxsock" SysSock.Use="off")'; echo "input(type=\"imuxsock\" Socket=\"$target\")" ;;
			esac
			printf '%s\n' 'template(name="fmt" type="string" string="%timegenerated:::date-rfc3339% %hostname% %syslogtag%%msg%\n")'
			echo "action(type=\"omfile\" file=\"$out\" template=\"fmt\")"
		} > "$tmp/rsyslog.conf"
		cp "$tmp/rsyslog.conf" "$tmp/last.conf" ;;
	syslog-ng)
		{
			echo '@version: 4.2'
			echo 'options { stats(freq(0)); };'
			case $mode in
			udp) echo "source s { network(ip(\"127.0.0.1\") port($target) transport(\"udp\")); };" ;;
			tcp) echo "source s { network(ip(\"127.0.0.1\") port($target) transport(\"tcp\")); };" ;;
			unix) echo "source s { unix-dgram(\"$target\"); };" ;;
			esac
			printf '%s\n' "destination d { file(\"$out\" template(\"\${ISODATE} \${HOST} \${PROGRAM}[\${PID}]: \${MSG}\\n\")); };"
			echo 'log { source(s); destination(d); };'
		} > "$tmp/syslog-ng.conf"
		cp "$tmp/syslog-ng.conf" "$tmp/last.conf" ;;
	vector)
		case $mode in unix) return 1 ;; esac
		mkdir -p "$tmp/vdata"
		{
			echo "data_dir = \"$tmp/vdata\""
			echo '[sources.in]'
			echo 'type = "syslog"'
			echo "mode = \"$mode\""
			echo "address = \"127.0.0.1:$target\""
			echo '[sinks.out]'
			echo 'type = "file"'
			echo 'inputs = ["in"]'
			echo "path = \"$out\""
			echo 'encoding.codec = "text"'
		} > "$tmp/vector.toml"
		cp "$tmp/vector.toml" "$tmp/last.conf" ;;
	otelcol)
		case $mode in unix) return 1 ;; esac
		{
			echo 'receivers:'
			echo '  syslog:'
			echo '    protocol: rfc5424'
			echo "    $mode:"
			echo "      listen_address: \"127.0.0.1:$target\""
			echo 'exporters:'
			echo '  file:'
			echo "    path: $out"
			echo 'service:'
			echo '  telemetry:'
			echo '    metrics:'
			echo '      level: none'
			echo '    logs:'
			echo '      level: error'
			echo '  pipelines:'
			echo '    logs:'
			echo '      receivers: [syslog]'
			echo '      exporters: [file]'
		} > "$tmp/otelcol.yaml"
		cp "$tmp/otelcol.yaml" "$tmp/last.conf" ;;
	esac
}

# launch COLLECTOR MODE OUT [EXTRA gsyslog options]: starts it; $pid, $target; waits until it
# takes a message (probes until one reaches OUT)
launch() {
	coll=$1 mode=$2 out=$3
	shift 3
	rm -f "$tmp/sock" "$out"
	: > "$out"
	config "$coll" "$mode" "$out"
	case $coll in
	gsyslog | gsyslog1 | gsyslog-go | gsyslog-go1 | gsyslog-rs | gsyslog-rs1)
		case $mode in
		udp) set -- -u 15140 "$@" ;;
		tcp) set -- -t 15140 "$@" ;;
		unix) set -- -s "$tmp/sock" "$@" ;;
		esac
		opts=
		case $coll in
		gsyslog | gsyslog1) bin=$tmp/gsyslog opts=${GSYSLOG_OPTS:-} ;;
		gsyslog-go*) bin=$tmp/gs-go ;;
		gsyslog-rs*) bin=$tmp/gs-rs ;;
		esac
		pre=
		case $coll in *1) pre="taskset -c 0" ;; esac
		case $coll in gsyslog-go1) pre="env GOMAXPROCS=1 $pre" ;; esac
		# shellcheck disable=SC2086
		$pre "$bin" -o "$out" -m 65535 -T T $opts "$@" > /dev/null 2> "$tmp/coll.err" & ;;
	rsyslogd) rsyslogd -n -f "$tmp/rsyslog.conf" -i "$tmp/rsyslog.pid" > "$tmp/coll.err" 2>&1 & ;;
	syslog-ng) syslog-ng -F -f "$tmp/syslog-ng.conf" --pidfile="$tmp/syslog-ng.pid" --persist-file="$tmp/syslog-ng.persist" -c "$tmp/syslog-ng.ctl" --no-caps > "$tmp/coll.err" 2>&1 & ;;
	vector) "$bin_vector" --config "$tmp/vector.toml" --quiet > "$tmp/coll.err" 2>&1 & ;;
	otelcol) "$bin_otelcol" --config "$tmp/otelcol.yaml" > "$tmp/coll.err" 2>&1 & ;;
	esac
	pid=$!
	i=0
	while ! grep -q 'seq=-1' "$out"; do
		i=$((i + 1))
		[ $i -lt 100 ] || { cat "$tmp/coll.err" >&2; fail "$coll ($mode) did not start or take a message in 20 s"; }
		kill -0 "$pid" 2> /dev/null || { cat "$tmp/coll.err" >&2; fail "$coll ($mode) died at start"; }
		printf '<13>1 2026-11-30T23:10:00Z h probe 1 - - seq=-1\n' > "$tmp/probe.txt"
		"$tmp/send" "$mode" "$target" @"$tmp/probe.txt" > /dev/null 2>&1 || true
		sleep 0.2
	done
}

# stop: SIGTERM, wait for it to end (it flushes); a collector may exit non-zero after a signal
stop() {
	kill -TERM "$pid" 2> /dev/null || true
	wait "$pid" 2> /dev/null || true
	pid=
}

idle() { # PID: until its CPU time has stopped changing (at most 60 s)
	prev=-1 stable=0 lastchange=$(cs) waited=0
	while [ $stable -lt 6 ] && [ $waited -lt 1200 ]; do
		sleep 0.05
		waited=$((waited + 1))
		kill -0 "$1" 2> /dev/null || fail "the collector died"
		t=$(ticks "$1")
		if [ "$t" = "$prev" ]; then stable=$((stable + 1)); else stable=0 prev=$t lastchange=$(cs); fi
	done
}

echo
printf '%-9s %-5s %6s %9s %9s %8s %7s %9s %9s %17s\n' collector mode size sent msgs/s MB/s lost% us/msg peak_KB "rss_KB_10%-end"
run() { # COLLECTOR MODE SIZE COUNT
	coll=$1 mode=$2 size=$3 count=$4
	out=$tmp/out.log
	case $coll:$mode in
	vector:unix | otelcol:unix)
		printf '%-9s %-5s %6d %9s %9s %8s %7s %9s %9s %17s\n' "$coll" "$mode" "$size" - n/a - - - - -
		return 0 ;;
	esac
	fmt=mix
	[ "$coll" != otelcol ] || fmt=5424
	launch "$coll" "$mode" "$out"
	first=$((count / 10))
	c0=$(ticks "$pid")
	t0=$(cs)
	SEND_PACE=0 SEND_FORMAT=$fmt "$tmp/send" "$mode" "$target" "$first" "$size" b > /dev/null || fail "the sender failed"
	idle "$pid"
	rss1=$(vm "$pid" VmRSS)
	SEND_FROM=$first SEND_PACE=0 SEND_FORMAT=$fmt "$tmp/send" "$mode" "$target" $((count - first)) "$size" b > /dev/null || fail "the sender failed"
	idle "$pid"
	end=$lastchange
	c1=$(ticks "$pid")
	rss2=$(vm "$pid" VmRSS)
	peak=$(vm "$pid" VmHWM)
	stop
	lines=$(grep -ao 'seq=[0-9][0-9]*' "$out" | sort -u | wc -l) # distinct: the Collector's JSON holds a message twice
	[ "$lines" -gt 0 ] || fail "$coll $mode $size: nothing written"
	el=$((end - t0))
	[ $el -gt 0 ] || el=1
	awk -v c="$coll" -v m="$mode" -v sz="$size" -v n="$count" -v w="$lines" -v el="$el" -v t="$((c1 - c0))" -v hz="$CPT" -v r1="$rss1" -v r2="$rss2" -v pk="$peak" \
		'BEGIN { s = el / 100; printf "%-9s %-5s %6d %9d %9d %8.1f %7.2f %9.2f %9d %8d ->%7d\n", c, m, sz, n, w / s, w * sz / s / 1048576, (n - w) * 100 / n, t / hz * 1e6 / w, pk, r1, r2 }'
}
for size in $sizes; do
	count=$n
	[ $((count * size)) -le "$bytes" ] || count=$((bytes / size))
	[ "$count" -ge 10 ] || count=10
	for mode in $modes; do
		for coll in $have; do
			run "$coll" "$mode" "$size" "$count"
		done
	done
done

echo
echo "malformed input: $(grep -c '' tests/syslog/malformed.txt) messages over UDP, then a canary"
printf '%-9s %5s %5s %7s %7s %10s %s\n' collector alive lines forged ctl_lines canary note
msgs=$(grep -c '' tests/syslog/malformed.txt)
for coll in $have; do
	out=$tmp/out.log
	launch "$coll" udp "$out"
	: > "$out"
	fmt=mix
	"$tmp/send" udp "$target" @tests/syslog/malformed.txt > /dev/null || fail "the sender failed"
	sleep 1
	idle "$pid"
	alive=yes
	kill -0 "$pid" 2> /dev/null || alive=no
	stop
	lines=$(grep -ac '' "$out" || true)
	forged=$(grep -ac '^FORGED' "$out" || true)
	ctl=$(LC_ALL=C grep -ac "[$(printf '\001-\010\013-\037\177')]" "$out" || true)
	canary=$(grep -ao 'CANARY-LAST' "$out" | sort | uniq -c | awk '{ print $1 }' | head -n 1)
	[ -n "$canary" ] || canary=0
	printf '%-9s %5s %5s %7s %7s %10s %s\n' "$coll" "$alive" "$lines" "$forged" "$ctl" "$canary" "(of $msgs sent)"
	[ "$alive" = yes ] || fail "$coll died on the malformed corpus"
done
echo
echo "last configuration written ($coll, udp):"
sed 's/^/  /' "$tmp/last.conf" 2> /dev/null || true
