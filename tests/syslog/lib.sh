# Helpers shared by tests/syslog.sh and tests/syslogquick.sh (sourced, not run). The
# caller has set $tmp, $g (gsyslog), $s (the sender), $pids, and defines fail().

# start NAME ARGS...: gsyslog in the background; waits until it listens (as many
# lines as it has listeners). Its stderr is $tmp/NAME.err.
start() {
	name=$1
	shift
	"$g" "$@" > /dev/null 2> "$tmp/$name.err" &
	pid=$!
	pids="$pids $pid"
	eval "pid_$name=$pid"
	want=0
	for a in "$@"; do
		case $a in -u | -s | -t) want=$((want + 1)) ;; esac
	done
	i=0
	while [ "$(grep -c '^gsyslog: \(udp port\|unix\|tcp port\)' "$tmp/$name.err")" -lt "$want" ]; do
		i=$((i + 1))
		[ $i -lt 100 ] || { cat "$tmp/$name.err" >&2; fail "$name did not start"; }
		sleep 0.05
	done
}
port() { sed -n "s/^gsyslog: $2 port //p" "$tmp/$1.err"; }
# stop NAME: SIGTERM, a clean exit, the last counters line into $last
stop() {
	eval "pid=\$pid_$1"
	kill -TERM "$pid"
	st=0
	wait "$pid" || st=$?
	[ $st = 0 ] || { cat "$tmp/$1.err" >&2; fail "$1 ended with status $st"; }
	last=$(grep '^gsyslog: received=' "$tmp/$1.err" | tail -n 1)
	[ -n "$last" ] || { cat "$tmp/$1.err" >&2; fail "$1 printed no counters"; }
}
# val KEY: a counter of $last
val() { printf '%s\n' "$last" | tr ' ' '\n' | sed -n "s/^$1=//p"; }
# want KEY VALUE
want() { [ "$(val "$1")" = "$2" ] || fail "$name: $1=$(val "$1"), wanted $2 ($last)"; }
# the counters add up
ident() {
	sum=$(($(val filtered) + $(val written) + $(val dropped_queue) + $(val dropped_sink) + $(val dropped_toolong) + $(val dropped_shutdown)))
	[ "$(val received)" = "$sum" ] || fail "$name: received=$(val received) but the rest add up to $sum ($last)"
}
# seqs FILE TAG: how many distinct seq numbers the messages of app TAG have, and how many lines
seqs() { sed -n "s/.* $2\[1\]: seq=\([0-9]*\) .*/\1/p" "$1" | sort -n | uniq | wc -l; }
lines() { sed -n "s/.* $2\[1\]: seq=\([0-9]*\) .*/\1/p" "$1" | wc -l; }
