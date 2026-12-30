#!/bin/sh
# make check-fanout [CLIENTS=1000] [REQS=100000] [DELAY=50ms] [THREADS=8]:
# examples/gfan (each request asks an upstream two questions at once; each
# answer takes DELAY) under h2load, on one thread and on THREADS, then the
# same in Go: on one core (GOMAXPROCS=1) and on all. The ideal is CLIENTS /
# DELAY requests a second: at 50 ms waiting dominates, at 5 ms the CPU.
# Needs go and h2load; each process stays under 4,096 open files at the
# defaults. A run fails if any request isn't a 2xx (gfan answers 502 when the
# upstream fails, as when it runs out of descriptors) or if the fastest took
# less than DELAY, which no request that reached the upstream can. It does
# not judge throughput: the numbers are a measurement (make compare is the
# gate for speed).
set -eu
clients=${CLIENTS:-1000}
reqs=${REQS:-100000}
delay=${DELAY:-50ms}
threads=${THREADS:-8}
. tests/lib.sh
# gfan answers 502 when it runs out
need_files "$(fanout_files "$clients")" "check-fanout ($clients clients)"
export GXC=${GXC:-$(pwd)/gxc}
tmp=$(mktemp -d)
bad=0
# DELAY in microseconds (h2load's units: us, ms, s)
us() { awk -v t="$1" 'BEGIN { n = t + 0; u = t; sub(/^[0-9.]+/, "", u)
	print int(n * (u == "us" ? 1 : u == "ms" ? 1000 : u == "s" ? 1000000 : u == "m" ? 60000000 : 0)) }'; }
delay_us=$(us "$delay")
# an unparsed DELAY is 0 us, which would switch the latency check off
[ "$delay_us" -gt 0 ] || { echo "FAIL: check-fanout: DELAY=$delay is not a number with a unit (us, ms, s, m)" >&2; exit 1; }
[ "$reqs" -ge 1 ] || { echo "FAIL: check-fanout: REQS=$reqs: no request to make" >&2; exit 1; }
trap 'for p in "$tmp"/*.pid; do [ -e "$p" ] && kill "$(cat "$p")" 2>/dev/null; done; rm -rf "$tmp"' EXIT
trap 'exit 1' INT TERM # the EXIT trap then stops the servers
# gfan listens with SO_REUSEPORT: a server left on 7100 (another check-fanout
# running, or one killed half-way) would silently take a share of the load
# and fail it (nightly 2026-10-31). The ports must be free.
for port in 7100 7101; do
	if curl -s -o /dev/null --max-time 2 "http://127.0.0.1:$port/"; [ $? -ne 7 ]; then
		echo "FAIL: port $port is in use (another check-fanout?)" >&2
		exit 1
	fi
done
sh tools/gx -o "$tmp/gfan" examples/gfan.gx
(cd tests/fanout && go build -o "$tmp/upstream" upstream.go && go build -o "$tmp/gofan" server.go)
"$tmp/upstream" -port 7101 -delay "$delay" & echo $! > "$tmp/upstream.pid"
run() { # name port command...
	name=$1 port=$2
	shift 2
	"$@" 2> "$tmp/$name.err" &
	echo $! > "$tmp/$name.pid"
	sleep 0.5
	curl -s "http://127.0.0.1:$port/check" | grep -q '/a/check /b/check' || { echo "$name: wrong answer" >&2; exit 1; }
	echo "== $name"
	h2load --h1 -c "$clients" -t 8 -n "$reqs" "http://127.0.0.1:$port/x" > "$tmp/h2load.out"
	grep -E 'finished in|requests:|status codes|min  *max|request  *:' "$tmp/h2load.out"
	ok=$(awk '/^status codes:/ { print $3 + 0 }' "$tmp/h2load.out")
	min=$(us "$(awk '/^request  *:/ { print $3 }' "$tmp/h2load.out")")
	if [ "${ok:-0}" -ne "$reqs" ]; then
		echo "FAIL: $name: $((reqs - ${ok:-0})) of $reqs requests were not 2xx" >&2
		bad=1
	fi
	if [ "$min" -lt "$delay_us" ]; then
		echo "FAIL: $name: the fastest request took less than $delay: it can't have reached the upstream" >&2
		bad=1
	fi
	awk '/^VmHWM/ { print "server memory: peak " $2 " kB" }' "/proc/$(cat "$tmp/$name.pid")/status"
	kill "$(cat "$tmp/$name.pid")"
	rm -f "$tmp/$name.pid"
	sleep 0.5
}
run gfan 7100 "$tmp/gfan" -p 7100 7101
run "gfan-$threads-threads" 7100 "$tmp/gfan" -p 7100 -t "$threads" 7101
run go-1core 7102 env GOMAXPROCS=1 "$tmp/gofan" -port 7102 -upstream 7101
run go 7102 "$tmp/gofan" -port 7102 -upstream 7101
[ "$bad" -eq 0 ]
