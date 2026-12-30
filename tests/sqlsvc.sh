#!/bin/sh
# make check-sqlsvc: examples/gsql.gx, an HTTP service over SQLite whose
# queries are blocks calls: the routes and their statuses, the data kept
# across a restart, and what blocks is for: fast requests are answered
# while a slow query runs (they take about as long as when it is idle; without
# blocks they wait for the query). Needs SQLite's headers and python3 (the
# client). Honours GXC and CC.
set -eu
tmp=$(mktemp -d)
pid=
trap '[ -z "$pid" ] || kill "$pid" 2>/dev/null; rm -rf "$tmp"' EXIT
export GXC=${GXC:-./gxc}
cc=${CC:-cc}
fail() { echo "FAIL: gsql: $*" >&2; exit 1; }

printf '#include <sqlite3.h>\nint main(void) { return sqlite3_libversion_number() > 0 ? 0 : 1; }\n' > "$tmp/probe.c"
if ! $cc -o "$tmp/probe" "$tmp/probe.c" -lsqlite3 2>/dev/null; then
	echo "check-sqlsvc: cannot compile and link against SQLite; install sqlite-dev (Alpine: apk add sqlite-dev)" >&2
	exit 1
fi
command -v python3 > /dev/null || { echo "check-sqlsvc: needs python3" >&2; exit 1; }

sh tools/gx -o "$tmp/gsql" examples/gsql.gx

start() { # the port of a server on $tmp/kv.db, in $port
	"$tmp/gsql" -p 0 "$tmp/kv.db" 2> "$tmp/err" &
	pid=$!
	i=0
	while ! grep -q 'listening on port' "$tmp/err" && [ $i -lt 100 ]; do
		sleep 0.05
		i=$((i + 1))
	done
	port=$(sed -n 's/.*listening on port \([0-9]*\)$/\1/p' "$tmp/err")
	[ -n "$port" ] || fail "did not start: $(cat "$tmp/err")"
}
stop() {
	kill -TERM "$pid"
	st=0
	wait "$pid" 2>/dev/null || st=$?
	[ "$st" = 0 ] || fail "the server's status $st after SIGTERM (a clean stop is 0)"
	pid=
}

start
python3 -I - "$port" <<'PY' || fail "routes"
import sys, urllib.request, urllib.error
base = "http://127.0.0.1:" + sys.argv[1]

def call(method, path, data=None):
    req = urllib.request.Request(base + path, data=data, method=method)
    try:
        with urllib.request.urlopen(req, timeout=10) as r:
            return r.status, r.read()
    except urllib.error.HTTPError as e:
        return e.code, e.read()

def expect(got, want, what):
    if got != want:
        sys.exit("%s: got %r, expected %r" % (what, got, want))

expect(call("PUT", "/kv/a", b"hello"), (201, b"stored 5 bytes\n"), "PUT new")
expect(call("PUT", "/kv/a", b"world!"), (200, b"stored 6 bytes\n"), "PUT replace")
expect(call("GET", "/kv/a"), (200, b"world!"), "GET")
expect(call("GET", "/kv/nope")[0], 404, "GET missing")
blob = bytes(range(256)) * 4
expect(call("PUT", "/kv/blob", blob)[0], 201, "PUT bytes")
expect(call("GET", "/kv/blob"), (200, blob), "GET bytes, NULs and all")
expect(call("PUT", "/kv/empty", b"")[0], 201, "PUT empty")
expect(call("GET", "/kv/empty"), (200, b""), "GET empty")
expect(call("GET", "/count"), (200, b"3\n"), "count")
expect(call("DELETE", "/kv/a")[0], 204, "DELETE")
expect(call("DELETE", "/kv/a")[0], 404, "DELETE again")
expect(call("GET", "/count"), (200, b"2\n"), "count after")
expect(call("GET", "/slow?n=1000"), (200, b"counted 1000\n"), "slow, small")
expect(call("GET", "/slow?n=0")[0], 400, "slow, bad n")
expect(call("POST", "/kv/a", b"x")[0], 405, "POST")
expect(call("GET", "/elsewhere")[0], 404, "unknown path")
PY

# the data stays across a restart
stop
start
python3 -I - "$port" <<'PY' || fail "after a restart"
import sys, urllib.request
r = urllib.request.urlopen("http://127.0.0.1:" + sys.argv[1] + "/count", timeout=10)
sys.exit(0 if r.read() == b"2\n" else "the count changed")
PY

# fast requests while a slow query runs
python3 -I - "$port" <<'PY' || fail "a slow query held the fast requests"
import sys, threading, time, urllib.request
base = "http://127.0.0.1:" + sys.argv[1]

def get(path):
    with urllib.request.urlopen(base + path, timeout=60) as r:
        return r.read()

def fast(n):
    t = time.time()
    for _ in range(n):
        get("/kv/empty")
    return time.time() - t

fast(20) # warm up
idle = min(fast(50) for _ in range(3))

# a query of about one second at the least, whatever the machine
n = 2000000
while True:
    t = time.time()
    get("/slow?n=%d" % n)
    took = time.time() - t
    if took >= 1.0:
        break
    n *= 2 if took < 0.25 else 1.5
    n = int(n)

done = {}
def slow():
    t = time.time()
    get("/slow?n=%d" % n)
    done["slow"] = time.time() - t
th = threading.Thread(target=slow)
th.start()
time.sleep(0.15) # the query is running
during = fast(50)
still_running = th.is_alive()
th.join()
print("gsql: 50 fast requests: %.3f s idle, %.3f s during a %.2f s query" % (idle, during, done["slow"]))
if not still_running:
    sys.exit("the slow query ended before the fast requests did: raise n")
if during > idle * 3 + 0.15:
    sys.exit("the fast requests took %.3f s during the query, %.3f s idle" % (during, idle))
PY
stop
echo "check-sqlsvc: ok"
