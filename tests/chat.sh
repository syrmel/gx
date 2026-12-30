#!/bin/sh
# make check-chat [CONNS=10000] [SECS=20] [THREADS=8]: examples/gchat against
# the Go load client (tests/chat/load.go), on one thread and on THREADS, then
# the Go reference server the same way (GOMAXPROCS=1 and =THREADS: the same
# number of cores as G, not all of the machine's). Each process
# needs CONNS + a few open files (ulimit -n; gchat -t also 2 * THREADS^2 for
# its pipes). Needs go and curl. A measurement, not a verdict: it fails on
# what would make the numbers empty: a port in use, a failed load client, no
# message sent, received or timed, a server that dies other than by SHUTDOWN.
set -eu
conns=${CONNS:-10000}
secs=${SECS:-20}
threads=${THREADS:-8}
. tests/lib.sh
need_files "$(chat_files "$conns" "$threads")" "check-chat ($conns connections, $threads threads)"
export GXC=${GXC:-$(pwd)/gxc}
tmp=$(mktemp -d)
trap 'for p in "$tmp"/*.pid; do [ -e "$p" ] && kill "$(cat "$p")" 2>/dev/null; done; rm -rf "$tmp"' EXIT
trap 'exit 1' INT TERM # the EXIT trap then stops the servers
sh tools/gx -o "$tmp/gchat" examples/gchat.gx
(cd tests/chat && go build -o "$tmp/load" load.go && go build -o "$tmp/gochat" server.go)
command -v curl > /dev/null || { echo "FAIL: check-chat: needs curl (a port check)" >&2; exit 1; }
# a server left on a port (another check-chat, or one killed half-way) would take the load
for port in 7070 7071; do
	if curl -s -o /dev/null --max-time 2 "http://127.0.0.1:$port/"; [ $? -ne 7 ]; then
		echo "FAIL: check-chat: port $port is in use" >&2
		exit 1
	fi
done
run() { # name port command...
	name=$1 port=$2
	shift 2
	"$@" 2> "$tmp/$name.err" &
	echo $! > "$tmp/$name.pid"
	sleep 0.5
	echo "== $name"
	"$tmp/load" -addr "127.0.0.1:$port" -conns "$conns" -room 100 -secs "$secs" -pid "$(cat "$tmp/$name.pid")" > "$tmp/$name.load" ||
		{ cat "$tmp/$name.load"; echo "FAIL: check-chat: $name: the load client failed" >&2; exit 1; }
	cat "$tmp/$name.load"
	sent=$(sed -n 's/^sent \([0-9]*\), received \([0-9]*\).*/\1/p' "$tmp/$name.load")
	recv=$(sed -n 's/^sent \([0-9]*\), received \([0-9]*\).*/\2/p' "$tmp/$name.load")
	timed=$(sed -n 's/.*(n=\([0-9]*\))$/\1/p' "$tmp/$name.load")
	[ "${sent:-0}" -gt 0 ] && [ "${recv:-0}" -gt 0 ] && [ "${timed:-0}" -gt 0 ] ||
		{ echo "FAIL: check-chat: $name: sent '${sent:-}', received '${recv:-}', timed '${timed:-}': the numbers above are empty" >&2; exit 1; }
	st=0
	wait "$(cat "$tmp/$name.pid")" 2>/dev/null || st=$?
	[ "$st" = 0 ] || { echo "FAIL: check-chat: $name: the server's status $st after SHUTDOWN" >&2; cat "$tmp/$name.err" >&2; exit 1; }
	rm -f "$tmp/$name.pid"
}
run gchat 7070 "$tmp/gchat" 7070
run "gchat-$threads-threads" 7070 "$tmp/gchat" -t "$threads" 7070
run go-1core 7071 env GOMAXPROCS=1 "$tmp/gochat" -port 7071
run "go-$threads-cores" 7071 env GOMAXPROCS="$threads" "$tmp/gochat" -port 7071
